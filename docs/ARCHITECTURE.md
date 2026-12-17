# GTA Spatial WM — Arquitectura

Gestor de ventanas espacial: aplicaciones Wayland nativas de Linux renderizadas como planos
3D dentro de GTA V (Legacy, DX11) ejecutándose bajo Proton + DXVK en una AMD BC-250.

## Estructura de archivos

```
gta-spatial-wm/                         (estructura fija: ver docs/AGENTS.md)
├── README.md, LICENSE
├── docs/
│   ├── ARCHITECTURE.md                 ← este documento
│   └── AGENTS.md                       ← guía para agentes: estructura, pruebas en la BC-250, trampas
├── source/                             ← TODO el código del producto
│   ├── gta-wayland-compositor/         ← proceso 1: Rust, nativo Linux
│   │   ├── Cargo.toml, .cargo/config.toml (target-dir = debug/cargo-target)
│   │   └── src/{main,ipc,wayland,input}.rs
│   ├── spatial-wayland-asi/            ← proceso 2: plugin C++20 dentro de GTA5.exe (Wine)
│   │   ├── Makefile                    ← MinGW + dlltool; objetos en debug/, .asi en target/
│   │   ├── SpatialWayland.ini
│   │   ├── sdk/ScriptHookV.def         ← importación de ScriptHookV.dll con nombres MSVC (sin SDK)
│   │   ├── include/  gta_wayland_ipc.h (ESPEJO de ipc.rs), shv.h, natives_min.h, config.h,
│   │   │             ipc_client.h, rage_math.h, scene.h, renderer.h, input_bridge.h,
│   │   │             spatial_manager.h
│   │   └── src/      dllmain, config, ipc_client, rage_math, scene, renderer (+shaders.hlsl.inc),
│   │                 input_bridge (filtro AltGr), spatial_manager
│   └── session/                        ← integración con el sistema
│       ├── start-gta-wm.sh             ← compositor (systemd-run) + gamescope + Steam + GTA V
│       ├── gta5-spatial.desktop        ← /usr/share/wayland-sessions/
│       └── gta-wayland-compositor.service
├── scripts/                            ← herramientas de desarrollo (no van al producto)
│   ├── bc250.py                        ← SSH/SFTP a la BC-250 (paramiko en tools/)
│   ├── bc250_compositor.sh             ← arranca/para el compositor de pruebas en la BC-250
│   ├── shm_probe.py                    ← simulador del lado GTA: frames PNG + eventos
│   └── user/                           ← scripts para el usuario
├── tools/   (ignorado) DirectXMath, pylibs, toolchains portables, credenciales *.secret
├── target/  (ignorado) productos: SpatialWayland.asi, gta-wayland-compositor
├── debug/   (ignorado) objetos, cargo-target, logs temporales
├── frames/  (ignorado) capturas de las pruebas (evaluación visual)
└── assets/  (ignorado)
```

## Flujo de datos

```
 apps Wayland (foot, firefox, …)
        │  wl_shm buffers (ARGB/XRGB8888)
        ▼
 gta-wayland-compositor  ── copia CPU + composición (subsuperficies, popups, recorte CSD)
        │  triple buffer por slot (atómicos, sin locks)          ▲ cola SPSC de eventos
        ▼                                                         │ (ratón UV, teclas, F10…)
 /dev/shm/gta_wayland_ipc  (199 229 440 B)  ◄────────────────────┘
        │  Z:\dev\shm\gta_wayland_ipc  (CreateFileA + MapViewOfFile en Wine)
        ▼
 SpatialWayland.asi (GTA5.exe) ── Map(WRITE_DISCARD) → ID3D11Texture2D BGRA → quads 3D
```

## Contrato de memoria compartida (versión 1)

| Offset     | Estructura           | Tamaño                    | Escritor                         |
|------------|----------------------|---------------------------|----------------------------------|
| `0x0`      | `Header`             | 256 B                     | compositor (excepto `client_heartbeat` y `work_width/height` 120‥127, de GTA) |
| `0x1000`   | `Slot[8]`            | 8 × 512 B                 | compositor; bloque de colocación (432‥483) y `consumer_front` solo GTA; contadores de peticiones del cliente 484‥499 (compositor) |
| `0x2000`   | `RingHeader`         | 128 B                     | `head` GTA, `tail` compositor    |
| `0x2080`   | `Event[1024]`        | 32 KiB                    | GTA                              |
| `0x10000`  | buffers de píxeles   | 24 × 8 298 496 B          | compositor (triple buffer)       |

Cada buffer = `FrameHeader` (64 B: width, height, stride, format, frame_seq, flags) + píxeles
BGRA8888 premultiplicados (`DXGI_FORMAT_B8G8R8A8_UNORM`, mezcla `ONE / INV_SRC_ALPHA`).

**Triple buffer**: `{producer_back, tb_middle&3, consumer_front}` es siempre una permutación
de `{0,1,2}`. El productor nunca toca `consumer_front` y el consumidor nunca toca
`producer_back`, por lo que no puede haber tearing. Al reconectar GTA, si la permutación no es
válida (GTA murió a mitad de un intercambio) se recalcula `front = 3 - middle - back`.

**Sesión**: `compositor_session` cambia en cada arranque; el plugin, al verlo cambiar, vuelve
a leer todo (head de la cola, `consumer_front`, generaciones).

**Persistencia**: el compositor no depende de GTA. Detecta la muerte del juego porque
`client_heartbeat` deja de avanzar 1,5 s → suelta teclas/botones y quita el foco; las apps
siguen vivas. La colocación 3D se guarda en el propio slot y el plugin la recupera al volver.

**Escritorio plano** (añadido sin cambiar tamaños, en campos que eran `reserved`):
- `Slot.move_serial` / `resize_serial` + `resize_edges` / `minimize_serial` (484‥499): el
  compositor los incrementa con `xdg_toplevel.move` / `resize` / `set_minimized`. GTA, si el
  botón izquierdo sigue pulsado sobre esa ventana, arrastra o redimensiona (enviando `RESIZE`) en
  su escritorio, o la minimiza en la barra de tareas.
- `Header.work_width/height` (120‥127): área de trabajo del escritorio plano (back buffer menos
  la barra de tareas). El compositor la usa como tamaño de las ventanas maximizadas.

**Catálogo de aplicaciones** (`0xB000`, hueco libre entre la cola y los píxeles): cabecera de
64 B (`seq` seqlock, impar = escribiendo, par = generación; `count`) y `count` nombres UTF-8 de
96 B. El compositor lo rellena con los `.desktop` visibles (`apps.rs`: usuario, sistema y
flatpak; sin `NoDisplay`/`Hidden`/`Terminal`; nombre en español si lo hay) al arrancar y cada
minuto. GTA lanza con `SPAWN` `code` 1, `value` = índice y `slot` = generación (si no coincide,
el compositor no lanza nada).

**Iconos**: el compositor (`icons.rs`) busca el `Icon=` de cada app en hicolor/breeze/Adwaita/
pixmaps, lo rasteriza a 48×48 (PNG con tiny-skia, SVG con resvg) y escribe
`/dev/shm/gta_wayland_icons` ("GTIC", generación del catálogo, número, tamaño, flags, píxeles
BGRA). El plugin lo lee por `Z:\dev\shm\...`. `Slot.app_index` (500) dice qué app es cada
ventana (por su `app_id`).

**Panel de Plasma** (escritorio GTA): `panel.rs` lee el panel del usuario
(`plasma-org.kde.plasma.desktop-appletsrc`: icono de Kickoff, `launchers=` del gestor de tareas,
paginador, mostrar escritorio, reloj) y escribe `/dev/shm/gta_wayland_panel` (clave=valor:
generación, índices de iconos extra —Kickoff, "escritorio normal", foto del usuario— y apps
ancladas). Los iconos extra van detrás de los de las apps en `gta_wayland_icons`, que busca primero
en el tema de iconos del usuario (kdeglobals [Icons] + `Inherits`). `SPAWN` `code` 2 = ir al
escritorio normal (el compositor ejecuta `GTA_WM_SWITCH_CMD`, por defecto `gta-escritorio normal`,
que minimiza GTA con un script de KWin).

**Bandeja** (`tray.rs`): un hilo consulta cada 2 s `wpctl get-volume @DEFAULT_AUDIO_SINK@`,
`nmcli`, `bluetoothctl show` y la distribución (`GTA_WM_XKB_LAYOUT` o kxkbrc) y, si cambia, escribe
`/dev/shm/gta_wayland_tray` (clave=valor: volume, muted, net, net_name, wifi_signal, bt_present,
bt_on, layout). El plugin lo relee cada segundo. Las acciones llegan con el evento `TRAY`.

## Eventos (GTA → compositor)

| type | nombre          | campos                                                    |
|------|-----------------|-----------------------------------------------------------|
| 1    | POINTER_MOTION  | `slot`, `x`=u, `y`=v ∈ [0,1] sobre la geometría de ventana |
| 2    | POINTER_BUTTON  | `code` = BTN_LEFT 0x110 / RIGHT 0x111 / MIDDLE 0x112…, `value` 1/0 |
| 3    | POINTER_AXIS    | `code` 0 vertical / 1 horizontal, `delta` en pasos de rueda |
| 4    | KEY             | `code` = scancode set1 \| extended<<8 \| VK<<16, `value` 1/0 |
| 5    | FOCUS           | `slot` o `0xFFFFFFFF`                                     |
| 6    | SPAWN           | `code` 0 = terminal configurada; 1 = app del catálogo (`value` índice, `slot` generación); 2 = escritorio normal |
| 7    | CLOSE           | `slot` → `xdg_toplevel.close`                             |
| 8    | RESIZE          | `slot`, `code` ancho px, `value` alto px                  |
| 9    | POINTER_LEAVE   | —                                                         |
| 10   | TRAY            | `code` 1 subir volumen / 2 bajar / 3 silenciar / 4 Bluetooth encender-apagar |

## Hilos dentro de GTA5.exe

| Hilo | Qué hace | Toca |
|---|---|---|
| Script (fibra de ScriptHookV) | nativos de cámara/jugador, raycast, teclas F, colocación, eventos de ratón | metadatos, bloque de colocación, cola |
| Render (callback de Present) | consume el triple buffer, sube texturas, dibuja (paneles 3D o el escritorio plano: fondo, ventanas, barra de tareas), latido | `consumer_front`, `client_heartbeat` |
| Render: captura de profundidad (`depth_capture.cpp`) | ganchos en la vtable del contexto D3D11 (inmediato y diferido) cuentan los usos de cada depth-stencil; en Present se elige el del tamaño de pantalla más usado (media móvil) y se lee con una SRV (`Texture2DMS` si hay MSAA). El shader de paneles descarta lo que queda detrás de la escena (profundidad invertida, near/far de `GET_FINAL_RENDERED_CAM_*_CLIP`) | vtables de `ID3D11DeviceContext` |
| Script: interfaz 2D (`ui.cpp`) | barra de tareas, menú Inicio y avisos dibujados por software (rectángulos propios + texto GDI), publicados como capas BGRA que el render sube solo cuando cambian | capas `ui::Layer` |
| Carga del fondo (hilo propio, una vez) | lee el fondo de KDE (`plasma-org.kde.plasma.desktop-appletsrc` por la unidad `Z:`), lo decodifica con WIC y lo escala | píxeles en RAM; la textura la crea el render |
| Ventana (callback de teclado de ScriptHookV + subclase propia de la ventana `grcWindow`) | detecta las teclas de `[Hotkeys]`; en modo escritorio la subclase se queda `WM_KEY*`/`WM_CHAR` antes que ScriptHookV (otros mods no los ven) y los reenvía; lee (sin consumir) `WM_INPUT` para el cursor 1:1 y los clics rápidos | cola, acumuladores de ratón |

Cámara y paneles se publican juntos en una instantánea por tick (`scene.h`), y el render
toma la de hace `CameraLatencyFrames` ticks para compensar el desfase entre la
actualización y el render de RAGE.

## Decisiones y límites conocidos

- **Solo `wl_shm`** (sin dmabuf/EGL): el compositor es headless y la textura cruza de proceso
  vía memoria. Terminales, editores y GTK/Qt funcionan; Chromium/Electron requieren
  `--disable-gpu` o caen solos a software.
- **Composición en CPU** a 60 Hz solo de los slots modificados (`dirty`); los frame callbacks
  se emiten a esa cadencia, así los clientes no renderizan más de lo que se muestra.
- **Recorte a la geometría de ventana**: las sombras CSD no se exportan; el plano 3D mide
  exactamente la ventana visible.
- **Grabs de popups simplificados**: un clic fuera cierra los menús; la navegación por
  teclado dentro de menús con grab depende del cliente.
- **GTA V Enhanced usa DX12**: el plugin D3D11 requiere la edición **Legacy** (DX11) con
  `-nobattleye` y ScriptHookV, solo modo historia.
- **Sin buffer de profundidad del juego** en el callback de Present: los paneles se dibujan
  por encima del mundo (sin oclusión por edificios).
