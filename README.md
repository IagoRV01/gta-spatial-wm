# GTA Spatial WM

Aplicaciones Wayland nativas de Linux (terminales, editores, navegadores) renderizadas como
planos 3D flotando en Los Santos, dentro de **GTA V Legacy (DX11)** bajo Steam/Proton + DXVK,
en una **AMD BC-250**. Arquitectura y contrato binario: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).
Guía para agentes/desarrolladores (estructura, pruebas en la BC-250): [docs/AGENTS.md](docs/AGENTS.md).

```
gta-wayland-compositor (Rust, Linux) ──/dev/shm/gta_wayland_ipc──► SpatialWayland.asi (C++, GTA5.exe en Wine)
```

## 0. Requisitos

| Pieza | Notas |
|---|---|
| GTA V **Legacy** (app 271590) | La edición **Enhanced (3240220) usa DX12**: el hook D3D11 no funciona en ella. En el juego: *Ajustes → Gráficos → Versión de DirectX → DirectX 11*. |
| Proton | Proton Experimental o GE-Proton recientes (DXVK incluido). |
| ScriptHookV | De dev-c.com (Alexander Blade). **Su versión debe coincidir con la build del juego**; tras cada actualización de GTA hay que actualizarlo. Solo modo historia. |
| gamescope, Steam | Para la sesión dedicada. |
| foot | Terminal por defecto de F10 (cámbiala con `GTA_WM_TERMINAL`). |
| BC-250 | Mesa/RADV reciente con soporte gfx1013 y tu configuración habitual de la placa (gobernador de frecuencias, reparto de memoria). El IPC usa ~200 MB de `/dev/shm`. |

Paquetes de compilación:

```bash
# Arch / CachyOS
sudo pacman -S --needed rustup libxkbcommon mingw-w64-gcc git make gamescope foot
rustup default stable

# Debian / Ubuntu
sudo apt install build-essential pkg-config libxkbcommon-dev g++-mingw-w64-x86-64 \
                 binutils-mingw-w64-x86-64 git make gamescope foot
curl https://sh.rustup.rs -sSf | sh

# Fedora
sudo dnf install gcc pkgconf libxkbcommon-devel mingw64-gcc-c++ git make gamescope foot rust cargo
```

## 1. Compilar e instalar el compositor

```bash
cd gta-spatial-wm/source/gta-wayland-compositor
cargo build --release          # binario en ../../debug/cargo-target/release/
install -Dm755 ../../debug/cargo-target/release/gta-wayland-compositor ~/.local/bin/gta-wayland-compositor
```

Prueba rápida sin GTA:

```bash
GTA_WM_XKB_LAYOUT=es gta-wayland-compositor &
WAYLAND_DISPLAY=wayland-gta foot &           # la ventana no se ve: vive en /dev/shm
xxd -l 16 /dev/shm/gta_wayland_ipc            # debe empezar por "GTWL"
```

Opciones: `gta-wayland-compositor --help` (`--xkb-layout es`, `--terminal`, `--spawn CMD`,
`--refresh 60`, `--size 1280x720`…).

## 2. Compilar el plugin `SpatialWayland.asi`

```bash
cd gta-spatial-wm/source/spatial-wayland-asi
make            # la 1.ª vez clona microsoft/DirectXMath (tag oct2024) en ../../tools/
```

Resultado: `target/SpatialWayland.asi` (en la raíz del proyecto). **No hace falta el SDK de ScriptHookV**: el `.lib` del
SDK es de MSVC y no enlaza con MinGW, así que `make` genera con `dlltool` una biblioteca de
importación desde `sdk/ScriptHookV.def` con los nombres exactos que exporta `ScriptHookV.dll`.

> El `<directxmath.h>` que trae mingw-w64 es un stub sin `XMMATRIX`; por eso el Makefile usa
> el DirectXMath oficial.

## 3. Dónde va cada archivo

Todo va en la **carpeta del juego** (junto a `GTA5.exe`), **no** en
`pfx/drive_c/windows/system32` del prefix. Rutas típicas:

```
Juego : ~/.local/share/Steam/steamapps/common/Grand Theft Auto V/
Prefix: ~/.local/share/Steam/steamapps/compatdata/271590/pfx/      (solo informativo)
```

(Si GTA está en otra biblioteca de Steam, usa `<biblioteca>/steamapps/common/Grand Theft Auto V/`.)

| Archivo | Origen | Destino |
|---|---|---|
| `ScriptHookV.dll` | zip de ScriptHookV (`bin/`) | carpeta del juego |
| `dinput8.dll` | zip de ScriptHookV (`bin/`, es el cargador ASI) | carpeta del juego |
| `SpatialWayland.asi` | `target/` | carpeta del juego |
| `SpatialWayland.ini` | `source/spatial-wayland-asi/` | carpeta del juego |

```bash
GTA="$HOME/.local/share/Steam/steamapps/common/Grand Theft Auto V"
cp ~/Descargas/ScriptHookV_*/bin/ScriptHookV.dll ~/Descargas/ScriptHookV_*/bin/dinput8.dll "$GTA/"
make -C source/spatial-wayland-asi install GTA_DIR="$GTA"
```

**Opciones de lanzamiento** de GTA V en Steam (Propiedades → General):

```
WINEDLLOVERRIDES="dinput8=n,b" %command% -nobattleye
```

`dinput8=n,b` hace que Wine cargue el `dinput8.dll` de ScriptHookV en lugar del suyo;
`-nobattleye` es obligatorio para que ScriptHookV funcione (solo modo historia).

## 4. Sesión de escritorio "GTA V Spatial WM"

```bash
sudo install -Dm755 source/session/start-gta-wm.sh /usr/local/bin/start-gta-wm.sh
sudo install -Dm644 source/session/gta5-spatial.desktop /usr/share/wayland-sessions/gta5-spatial.desktop
```

Cierra sesión y elige **GTA V Spatial WM** en tu gestor de inicio (GDM/SDDM/greetd). La sesión:

1. arranca `gta-wayland-compositor` como unidad transitoria de `systemd-run --user` (fuera
   del árbol de gamescope y de la sesión, así que sobrevive a cierres y reinicios de GTA),
2. lanza `gamescope -e -f -- steam -gamepadui -applaunch 271590 -nobattleye`,
3. al salir de gamescope cierra el compositor (salvo `GTA_WM_KEEP_COMPOSITOR=1`).

Otras formas de uso:

```bash
start-gta-wm.sh --nested            # gamescope en ventana dentro de tu escritorio (Steam cerrado)
start-gta-wm.sh --compositor-only   # solo el compositor; lanzas GTA desde tu Steam normal
```

Compositor permanente con systemd (opcional):

```bash
install -Dm644 source/session/gta-wayland-compositor.service ~/.config/systemd/user/gta-wayland-compositor.service
systemctl --user daemon-reload && systemctl --user enable --now gta-wayland-compositor
```

## 5. Controles

| Tecla | Acción |
|---|---|
| Mirar una ventana | Raycast continuo desde la cámara: borde cian + cursor en el punto apuntado |
| **F9** | Modo escritorio ⇄ modo juego: **GTA hace de escritorio** (ver abajo). El personaje, la cámara y el menú de pausa quedan bloqueados, el HUD de GTA se oculta, aparece la barra de tareas y ratón y teclado van a las ventanas. |
| **F10** | Trae la ventana activa a 2,5 m frente al jugador, mirando a la cámara. Si no hay ninguna, abre una terminal |
| **Shift+F10** | Abre una terminal nueva |
| **Shift+F9** | Cierra la ventana apuntada (no Ctrl+F10: en KDE es un atajo global de KWin) |
| **F11 + rueda** | Escala el tamaño físico (metros) de la ventana apuntada |
| **Shift+F11 + rueda** | Cambia la resolución en píxeles de la ventana apuntada |
| **F12** | Ancla / desancla la ventana apuntada al vehículo en el que vas (o a tu personaje si vas a pie) |

Las teclas se cambian en la sección `[Hotkeys]` de `SpatialWayland.ini` (`DesktopMode`, `Summon`,
`Scale`, `Anchor`; admite F1-F24, letras, `INSERT`, `PAGEUP`, `END`... o un código VK `0x..`).
Con otros mods conviene cambiarlas: Menyoo usa F8/F9, LocalOnline F10, GTAResort F6/F7/F9. Una
combinación que no choca con ninguno de ellos:

```ini
[Hotkeys]
DesktopMode=INSERT
Summon=PAGEUP
Scale=PAGEDOWN
Anchor=END
```

En modo escritorio el plugin se queda los mensajes de teclado de la ventana del juego antes que
ScriptHookV: lo que escribes en una ventana **no llega a los demás mods** (por ejemplo, la `M`
ya no abre el menú de interacción de Gori Online). Solo los mods que leen el teclado con
`GetAsyncKeyState` (algunas teclas de Menyoo) pueden seguir viéndolo.

### Escritorio GTA (`scripts/user/gta-escritorio`)

Una versión de GTA que hace de escritorio al iniciar sesión, con tu KDE a un clic:

- **Barra de tareas igual que tu panel de Plasma**, siempre visible: tu icono del menú de
  aplicaciones, paginador (GTA / KDE), tus apps ancladas (las mismas del panel, con los iconos
  de tu tema) y las abiertas agrupadas por app, ancla "Escritorio normal", reloj con fecha larga y
  "mostrar escritorio". Menú de aplicaciones como Kickoff (tu foto y nombre, buscador, Favoritos y
  Todas las aplicaciones). Se usa con el cursor del modo escritorio (Insert).
- **Bandeja del sistema**: distribución de teclado, Bluetooth (clic: encender/apagar), red,
  volumen (rueda: subir/bajar; clic: silenciar) y notificaciones (clic: repite el último aviso).
- **Botón Jugar** (mando, junto al paginador): devuelve el control del personaje y la cámara para
  moverte por GTA; la barra, sin HUD y sin tráfico se quedan igual. **Insert** vuelve al cursor.
- **Escritorio normal**: el paginador "KDE", el ancla o el botón del menú minimizan GTA; para volver,
  "Escritorio GTA" en el menú de aplicaciones de KDE (`gta-escritorio gta`).
- Sin HUD de GTA, **sin coches de NPCs** (`[World] Traffic=0`), sin policía, sin Gori Online y con
  LocalOnline sin servidor: entra solo como tu personaje con la partida local.
- Ventanas: mover por la barra de título o Alt+arrastrar; **redimensionar** por los bordes o con
  **Alt+clic derecho y arrastrar** (desde el borde/esquina más cercano, como KWin), desde 200×120
  hasta más allá de 1920×1080 (pasado ese límite crece el tamaño físico en el mundo); maximizar
  las hace más grandes en el mundo. Las ventanas se quedan donde las abres o las dejas (la barra
  ya no las trae delante; para eso está la tecla de invocar).
- Lo instala `scripts/bc250_install_escritorio.sh [autostart]` en `~/.local/share/gta-escritorio/`
  (lanzador + compositor), con el acceso "Escritorio GTA" y, con `autostart`, el arranque al
  iniciar sesión. Mientras corre, el lanzador deja `SpatialWayland.escritorio` (marcador para el
  plugin), aparta `GoriOnline.asi` y pone LocalOnline sin servidor; al cerrar GTA lo deja todo
  como estaba (el botón Jugar de Steam abre tu GTA normal). La portada de GTA está desactivada
  (Ajustes → Saving And Startup → Landing Page: Off) para entrar directo en el modo historia.

### Modo escritorio: GTA es el escritorio (`[Desktop] Style=3d`, por defecto)

Las ventanas son **objetos del mundo de GTA**: el personaje, los coches y los edificios que
quedan delante las tapan (el plugin lee la profundidad de la escena del juego), tienen un marco
oscuro y por detrás se ven como la trasera de un cartel (`[World] Occlusion=0` / `Bezel=0` para
desactivarlo). Al entrar en modo escritorio:

- Se oculta el **HUD de GTA** (radar, dinero, avisos, ayudas; `HideHud=0` lo deja) y vuelve al salir.
- Abajo aparece un **dock** flotante centrado, con los iconos reales de las aplicaciones:
  - **Inicio** (cuatro cuadrados, o la tecla **Menú** junto al Ctrl derecho, `StartMenu=` en
    `[Hotkeys]`; la tecla Windows la captura el escritorio real): menú en cuadrícula con todas las aplicaciones instaladas
    (las del menú de KDE, también flatpak) y buscador: escribe para filtrar, flechas para
    elegir, Intro para abrir, Esc para cerrar. La app se abre como ventana frente a tu personaje.
  - Un icono por ventana (pasa el cursor para ver su título): clic = darle el teclado (y
    traerla delante si no la tienes a la vista); clic en la activa = minimizarla; clic en una
    minimizada = recuperarla; botón central = cerrarla.
  - Reloj a la derecha y avisos encima (los del feed de GTA mientras dura el modo escritorio).
- El cursor se mueve 1:1 con el ratón; clic en una ventana del mundo para usarla.
- **Mover ventanas por el mundo**: arrastra su barra de título (o Alt+arrastrar desde cualquier
  punto). Sigue al cursor a la misma distancia mirando a la cámara; la rueda mientras arrastras
  la aleja (arriba) o la acerca (abajo). Si estaba anclada, se vuelve a anclar donde la sueltes.
- Lo que dibujan otros mods con sus propios nativos (por ejemplo el HUD de depuración de
  GTAResort, F6) y el contador de FPS del **overlay de Steam** no se pueden ocultar desde el
  plugin: Steam lo dibuja después del juego; se quita en Steam → Ajustes → En la partida.

`Style=flat` es la alternativa de escritorio 2D: un fondo opaco (`Wallpaper=auto` = el de KDE)
tapa el juego y las ventanas se ven planas, con su propia barra de tareas.

### Ventanas en el mundo

En modo escritorio el borde naranja indica qué ventana recibe el teclado (clic para cambiar).
Las ventanas nuevas aparecen solas frente al jugador. La posición de cada ventana se guarda en
la memoria compartida: si reinicias GTA, vuelven a su sitio (las ancladas reaparecen frente a ti).

## 6. Registros y diagnóstico

| Archivo | Contenido |
|---|---|
| `~/.local/state/gta-spatial-wm/compositor.log` | compositor (usa `RUST_LOG=debug` para más detalle) |
| `~/.local/state/gta-spatial-wm/session.log` | script de sesión y gamescope |
| `<carpeta del juego>/SpatialWayland.log` | plugin: mapeo IPC, D3DCompile, swapchain, avisos |
| `<carpeta del juego>/ScriptHookV.log` | carga de ScriptHookV y de los `.asi` |

Problemas frecuentes:

- **`SpatialWayland.log` no aparece** → ScriptHookV no carga: revisa `WINEDLLOVERRIDES`,
  `-nobattleye` y que la versión de ScriptHookV coincida con la del juego (`ScriptHookV.log`).
- **"El swapchain no pertenece a un dispositivo D3D11"** → estás en DX12 o en la edición Enhanced.
- **"No se encuentra Z:\dev\shm\gta_wayland_ipc"** → el compositor no está en marcha. (Proton
  corre dentro del contenedor pressure-vessel, que comparte `/dev` con el sistema.)
- **Las ventanas tiemblan o "nadan" al girar la cámara** → cambia `CameraLatencyFrames` (0/1/2)
  en `SpatialWayland.ini`. El hilo de script y el de render de RAGE van desfasados.
- **El cursor va muy rápido o muy lento** → `MouseSensitivity` en el `.ini` (0.08 ≈ 1:1,
  calibrado en la BC-250 con la sensibilidad de ratón por defecto de GTA).
- **Ctrl+F9 / Ctrl+F10 abren la vista de ventanas de KDE** → son atajos globales de KWin; por eso
  el plugin no usa esas combinaciones.
- **F12 hace capturas de pantalla** → es el atajo de Steam; cámbialo en Steam → Ajustes → En la partida.
- **Una tecla del plugin abre también el menú de otro mod** → cámbiala en `[Hotkeys]` (ver §5).
- **Con muchos mods la historia se queda para siempre en "Entering Story Mode"** → visto en la
  BC-250: el culpable era un `pc_settings.bin` viejo en
  `Documents/Rockstar Games/GTA V/Profiles/<id>/` (el perfil propio de la instancia de mods).
  Sin mods cargaba y con ellos se colgaba siempre. Cámbialo por el de un perfil que cargue (o
  bórralo: el juego lo regenera) y guarda el viejo aparte. No tiene que ver con SpatialWayland.
- **`@`, `#`, `€` (AltGr) no salen** → arranca el compositor con `GTA_WM_XKB_LAYOUT=es`.
- **Chromium/Electron no muestran nada** → solo hay `wl_shm` (sin dmabuf); usa
  `--ozone-platform=wayland --disable-gpu`. Firefox, GTK, Qt y terminales funcionan sin más.

## 7. Estado: probado en la BC-250 (2026-12-16)

Con GTA V Legacy 1.0.3889 + ScriptHookV v3889 bajo Proton Experimental, en KDE (Bazzite):

- El `.asi` (MinGW) carga, `D3DCompile` de Proton compila los shaders y el renderer D3D11 dibuja
  sobre DXVK; la región IPC se mapea desde Wine vía `Z:\dev\shm` y se sincroniza con el compositor.
- Konsole (flatpak) y kwrite aparecen como paneles 3D; F10, Shift+F10, F9 (modo escritorio con
  cursor, clics y menús desplegables), escritura con teclado real (distribución `es`), F11+rueda,
  F12 (anclado al jugador, sigue al caminar) y Shift+F9 verificados con entrada real (ydotool).
- Con el montaje de mods del usuario (Gori Online, LocalOnline, GTAResort, Menyoo, NativeTrainer,
  TrailerDirector, ReShade, x64i/x64j/update.rpf modificados) también funciona (2026-12-17), con
  las teclas en `INSERT/PAGEUP/PAGEDOWN/END` y el teclado del modo escritorio aislado de los mods
  (P y M escritas en una ventana no abren la pausa ni el menú de Gori Online). Instalado de forma
  permanente en esa instancia; carga en ~10 s tras `Creating threads`.
- Ventanas como objetos del juego (2026-12-17): el personaje tapa la ventana que tiene detrás
  (`frames/gta-110-oclusion.png`; profundidad MSAA x8 de la escena, invertida). Dock y menú
  Inicio con iconos reales (`frames/gta-111…112`).
- GTA como escritorio (2026-12-17, con los mods del usuario): HUD oculto, barra de tareas,
  menú Inicio con 69 apps y buscador ("dolph" → Intro abre Dolphin como panel 3D), minimizar
  desde la barra y volver al juego con el HUD intacto (capturas `frames/gta-104…109`).
- Escritorio plano (2026-12-17): fondo de KDE, KWrite a resolución nativa, escribir, mover por
  la barra de título, `+` de la barra de tareas, minimizar desde la miniatura, maximizar con el
  botón de la ventana y volver al juego con el HUD intacto (capturas `frames/gta-94…103`).
- Persistencia: la posición de cada ventana se restaura al reiniciar GTA; el compositor sobrevive
  a los cierres del juego y republica las ventanas al reconectarse.

## 8. Límites conocidos

- La oclusión usa la profundidad de la escena que GTA deja en su depth buffer (se detecta
  enganchando `OMSetRenderTargets`/`ClearDepthStencilView`). Con `CameraLatencyFrames` mal
  ajustado los bordes del personaje pueden "temblar" un píxel al girar rápido. Lo
  semitransparente (cristales, agua) no escribe profundidad y no tapa las ventanas.
- Composición por CPU y solo `wl_shm`; máximo 8 ventanas de hasta 1920×1080.
- Los menús desplegables se cierran al pulsar fuera; la navegación por teclado dentro de menús
  con *grab* depende de la aplicación.
- El cursor del modo escritorio usa el raw input (`WM_INPUT`) del ratón, 1:1 en píxeles; si el
  juego no recibe `WM_INPUT`, usa los deltas de `INPUT_LOOK_LR/UD` (limitados a ±1 por frame y
  afectados por la sensibilidad del ratón de GTA).
- En el escritorio plano el juego se sigue renderizando detrás del fondo (consume GPU igual).
