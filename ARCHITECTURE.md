# GTA Spatial WM — Arquitectura

Gestor de ventanas espacial: aplicaciones Wayland nativas de Linux renderizadas como planos
3D dentro de GTA V (Legacy, DX11) ejecutándose bajo Proton + DXVK en una AMD BC-250.

## Estructura de archivos

```
gta-spatial-wm/
├── ARCHITECTURE.md                     ← este documento
├── README.md                           ← guía de compilación e instalación
├── gta-wayland-compositor/             ← proceso 1: Rust, nativo Linux
│   ├── Cargo.toml
│   └── src/
│       ├── main.rs                     ← CLI, bucle calloop, socket wayland-gta, tick 2 ms
│       ├── ipc.rs                      ← layout de /dev/shm/gta_wayland_ipc + triple buffer + cola SPSC
│       ├── wayland.rs                  ← estado smithay, handlers xdg/shm/seat/data-device/output, composición CPU
│       └── input.rs                    ← eventos GTA → wl_pointer/wl_keyboard, scancode/VK → evdev → xkb
├── spatial-wayland-asi/                ← proceso 2: plugin C++20 dentro de GTA5.exe (Wine)
│   ├── Makefile                        ← x86_64-w64-mingw32-g++ + dlltool
│   ├── SpatialWayland.ini              ← configuración (latencia de cámara, sensibilidad…)
│   ├── sdk/ScriptHookV.def             ← importación de ScriptHookV.dll con nombres MSVC (sin SDK)
│   ├── include/
│   │   ├── gta_wayland_ipc.h           ← ESPEJO byte a byte de ipc.rs (static_asserts)
│   │   ├── shv.h                       ← exports de ScriptHookV + invocador de nativos + Vector3
│   │   ├── natives_min.h               ← nativos usados (CAM, PAD, ENTITY, PED, HUD) con sus hashes
│   │   ├── config.h                    ← .ini y registro
│   │   ├── ipc_client.h                ← mapeo de Z:\dev\shm\gta_wayland_ipc
│   │   ├── rage_math.h                 ← cámara RAGE (Z arriba, dextrógiro) → View/Projection D3D
│   │   ├── scene.h                     ← instantáneas script → render
│   │   ├── renderer.h                  ← D3D11 en el callback de Present
│   │   ├── input_bridge.h              ← teclado (ScriptHookV) y ratón → cola de eventos
│   │   └── spatial_manager.h           ← raycast, F9/F10/F11/F12, anclaje, persistencia
│   └── src/
│       ├── dllmain.cpp                 ← registro de script, teclado y Present en ScriptHookV
│       ├── config.cpp
│       ├── ipc_client.cpp              ← CreateFileA + MapViewOfFile, sesión, reparación del triple buffer
│       ├── rage_math.cpp
│       ├── scene.cpp
│       ├── renderer.cpp                ← guardado/restauración del pipeline, quads, cursor
│       ├── shaders.hlsl.inc            ← HLSL embebido para D3DCompile (vs_4_0/ps_4_0)
│       ├── input_bridge.cpp            ← incluye filtro AltGr (Ctrl sintético) para teclado español
│       └── spatial_manager.cpp
└── scripts/
    ├── start-gta-wm.sh                 ← compositor (setsid) + gamescope + Steam + GTA V
    ├── gta5-spatial.desktop            ← /usr/share/wayland-sessions/
    └── gta-wayland-compositor.service  ← unidad systemd de usuario opcional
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
| `0x0`      | `Header`             | 256 B                     | compositor (excepto `client_heartbeat`) |
| `0x1000`   | `Slot[8]`            | 8 × 512 B                 | compositor; bloque de colocación (432‥483) y `consumer_front` solo GTA |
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

## Eventos (GTA → compositor)

| type | nombre          | campos                                                    |
|------|-----------------|-----------------------------------------------------------|
| 1    | POINTER_MOTION  | `slot`, `x`=u, `y`=v ∈ [0,1] sobre la geometría de ventana |
| 2    | POINTER_BUTTON  | `code` = BTN_LEFT 0x110 / RIGHT 0x111 / MIDDLE 0x112…, `value` 1/0 |
| 3    | POINTER_AXIS    | `code` 0 vertical / 1 horizontal, `delta` en pasos de rueda |
| 4    | KEY             | `code` = scancode set1 \| extended<<8 \| VK<<16, `value` 1/0 |
| 5    | FOCUS           | `slot` o `0xFFFFFFFF`                                     |
| 6    | SPAWN           | `code` 0 = terminal configurada                           |
| 7    | CLOSE           | `slot` → `xdg_toplevel.close`                             |
| 8    | RESIZE          | `slot`, `code` ancho px, `value` alto px                  |
| 9    | POINTER_LEAVE   | —                                                         |

## Hilos dentro de GTA5.exe

| Hilo | Qué hace | Toca |
|---|---|---|
| Script (fibra de ScriptHookV) | nativos de cámara/jugador, raycast, teclas F, colocación, eventos de ratón | metadatos, bloque de colocación, cola |
| Render (callback de Present) | consume el triple buffer, sube texturas, dibuja, latido | `consumer_front`, `client_heartbeat` |
| Ventana (callback de teclado) | reenvía teclas en modo escritorio, detecta F9–F12 | cola |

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
