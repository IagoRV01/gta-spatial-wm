# Guía para agentes y desarrolladores

Léela entera antes de tocar nada. Arquitectura y contrato binario: [ARCHITECTURE.md](ARCHITECTURE.md).

## Qué es

Dos procesos que se comunican por `/dev/shm/gta_wayland_ipc`:

1. `source/gta-wayland-compositor` (Rust, smithay 0.7.0): compositor Wayland headless
   (`WAYLAND_DISPLAY=wayland-gta`) que compone cada ventana por CPU y la publica en la memoria
   compartida. Corre nativo en Linux y es independiente del juego.
2. `source/spatial-wayland-asi` (C++20, MinGW): plugin de ScriptHookV dentro de GTA5.exe
   (Proton/DXVK) que dibuja las ventanas como planos 3D y reenvía la entrada.

## Reglas de la carpeta (fijas, no crear otras carpetas en la raíz)

| Carpeta | Contenido | git |
|---|---|---|
| `source/` | todo el código del producto | sí |
| `docs/` | documentación para humanos y agentes | sí |
| `scripts/` | herramientas de desarrollo del agente; `scripts/user/` las del usuario | sí |
| `tools/` | dependencias clonadas/portables (DirectXMath, pylibs, credenciales `*.secret`) | no |
| `target/` | productos listos para probar (`SpatialWayland.asi`, binario del compositor) | no |
| `debug/` | objetos, `cargo-target`, logs temporales (borrable) | no |
| `frames/` | capturas de las pruebas (evaluación visual, permanentes) | no |
| `assets/` | datos pesados que no encajan en otro sitio | no |

Commits directos a `main` y push inmediato; sin ramas ni PRs. Autor: la cuenta de GitHub del
dueño (email noreply `309830649+IagoRV01@users.noreply.github.com`, ya en la config local).

## Nada permanente en ninguna máquina

- Windows (máquina de desarrollo): no instalar nada global. paramiko va en `tools/pylibs`
  (`pip install --target`). No dejar componentes de rustup ni caché de cargo/pip fuera del
  proyecto.
- BC-250 (`192.168.1.150`, credenciales en `tools/bc250.secret`, Bazzite inmutable): todo vive en
  `~/gta-spatial-wm-dev`. Rust portable en `tools/rustup` + `tools/cargo` (instalado con
  `--no-modify-path`). Procesos de larga duración con `systemd-run --user --collect` (unidad
  transitoria). Si se copian archivos al juego, **retirarlos al acabar** (ver abajo).

## Compilar

```bash
# Plugin (.asi) — en Windows con WinLibs MinGW (mingw32-make), o en Linux con mingw-w64:
cd source/spatial-wayland-asi && make          # -> target/SpatialWayland.asi
# En este Windows hace falta TMP/TEMP apuntando a %LOCALAPPDATA%\Temp y:
#   mingw32-make CXX=x86_64-w64-mingw32-g++ DLLTOOL=dlltool STRIP=strip SHELL=sh

# Compositor — en la BC-250 (Linux nativo):
python scripts/bc250.py sync
python scripts/bc250.py run 'export RUSTUP_HOME=$PWD/tools/rustup CARGO_HOME=$PWD/tools/cargo \
  PATH=$PWD/tools/cargo/bin:$PATH RUSTFLAGS="-L native=$PWD/tools/lib"; \
  cd source/gta-wayland-compositor && cargo build --release -j14 && cargo test --release'
```

`tools/lib/libxkbcommon.so` en la BC-250 es un enlace a `/usr/lib64/libxkbcommon.so.0` (no hay
paquete -devel y no se puede instalar).

## Probar en la BC-250 (obligatorio: todas las pruebas se hacen allí)

```bash
python scripts/bc250.py sync                                   # sube source/ y scripts/
python scripts/bc250.py run 'scripts/bc250_compositor.sh restart'   # compositor de pruebas (SIGTERM = salida limpia)
python scripts/bc250.py run 'GTA_WM_TERMINAL="flatpak run org.kde.konsole" scripts/bc250_compositor.sh restart'
python scripts/bc250.py run 'python3 scripts/shm_probe.py run spawn "wait-mapped 1 40" \
    "focus 0" "type 0 echo hola" "key 0 enter" "sleep 1" "frame 0 frames/x.png"'
python scripts/bc250.py get frames/x.png frames/x.png          # y mirarla
```

`shm_probe.py` hace de "GTA": latido, consumo del triple buffer → PNG, y eventos (`motion`,
`click`, `type`, `key`, `sc` scancode crudo, `scroll`, `focus`, `spawn`, `close`, `resize`).
Clientes Wayland disponibles en la BC-250: `kwrite`, `kate`, `dolphin` (nativos) y los flatpak
`org.kde.konsole`, `org.mozilla.firefox`. No hay foot/weston.

## Trampas ya encontradas (no repetirlas)

- `setsid` NO basta para que un proceso sobreviva a la sesión SSH: logind mata el scope.
  Usar `systemd-run --user --collect` (también lo hace `start-gta-wm.sh`).
- El `<directxmath.h>` de mingw-w64 es un stub sin `XMMATRIX`: se usa el DirectXMath oficial
  (`tools/DirectXMath`, tag `oct2024`, lo clona el Makefile).
- ScriptHookV exporta nombres C++ con decoración MSVC: no enlazar `ScriptHookV.lib`; usar
  `sdk/ScriptHookV.def` + dlltool. Si un nombre estuviera mal, el .asi no cargaría (comprobar con
  `objdump -p target/SpatialWayland.asi`).
- `near`/`far` son macros de `windows.h`.
- Los SRWLOCK no son recursivos: no llamar a `IpcClient::push`/`save_placement` con un
  `IpcClient::Reader` ya tomado (por eso `sample_slots` copia y `apply_samples` procesa).
- El tar de `bc250.py sync` pierde el bit de ejecución: `sync` hace `chmod +x` al extraer.
- Cualquier cambio del layout IPC: tocar `ipc.rs` y `gta_wayland_ipc.h` a la vez, subir
  `IPC_VERSION`, y dejar que los asserts de ambos lados lo validen.

## GTA V en la BC-250

- GTA V **Legacy** (app 271590) en `~/.local/share/Steam/steamapps/common/Grand Theft Auto V`
  (Wine lo ve como `S:\steamapps\...`). Steam corre en segundo plano (`-steamdeck -silent`).
- **Mods del usuario = instalación real** (desde el 2026-12-17, a petición suya: "desde Steam
  salía sin mods"). Del 16 al 17 dic vivieron en una instancia *overlay* de Ludora (`mods`) que
  solo se aplicaba al lanzarla con Ludora, así que el botón Jugar de Steam abría GTA limpio. Ahora
  sus archivos (Gori Online, LocalOnline, GTAResort, Menyoo, ReShade, RageOpenV + `mods/`,
  SpatialWayland con `[Hotkeys]` INSERT/PAGEUP/PAGEDOWN/END...) están en la carpeta del juego y
  su perfil con mods en `Documents/Rockstar Games/GTA V`. Copias: `GTA V.sin-mods-20261217`
  (Documents limpio) y `respaldo-mods-20261217` (Majestic Upscaler, pc_settings viejo) en
  `Documents/Rockstar Games/`. Las instancias `mods` y `spatialwayland` se borraron. Sus
  ayudantes `~/gta-mods-dir` y `~/gta.sh` se adaptaron (copias `.bak-20261217`). No tocar sus
  mods sin permiso; para cambiar solo el plugin: `scripts/bc250_gta.sh stop && ... update`.
- Todo con `scripts/bc250_gta.sh` (usa Ludora `launch_game` = botón Jugar, con el entorno de la sesión gráfica, que Steam
  necesita: sin `DISPLAY`/`XAUTHORITY`/`DBUS_SESSION_BUS_ADDRESS` el juego no arranca):
  ```
  scripts/bc250_gta.sh stop && scripts/bc250_gta.sh update && scripts/bc250_gta.sh start
  scripts/bc250_gta.sh wait-ingame 120     # ~2 min hasta "Launching main() for SpatialWayland.asi"
  scripts/bc250_gta.sh log 20 / shot frames/x.png / status
  ```
- Entrada real: `scripts/bc250_input.sh start|tap <evdev>|move dx dy|click|wheel n` (ydotool;
  F9=67, F10=68, F11=87, F12=88, Insert=110, RePág=104, AvPág=109, Fin=107, Shift=42, W=17,
  Esc=1, Enter=28). Pasa por el callback de teclado
  de ScriptHookV igual que un teclado físico.
- El log del plugin escribe cada 5 s una línea `render:` con paneles dibujados, distancia y posición
  en clip space del primer panel (`w` < 0 = detrás de la cámara).

### Trampas de GTA ya encontradas

- **Steam desconectado = GTA en offline.** Si al lanzar Steam pide echar otra sesión de la cuenta
  (`KickingOtherSession` en `~/.local/share/Steam/logs/console_log.txt`, p. ej. el usuario jugando
  en otro PC), la BC-250 puede quedar con `LogOff()` y `"WantsOfflineMode" "1"` en
  `config/loginusers.vdf`. Entonces el launcher de Rockstar da el error **code 133** ("unable to auto
  sign in to offline profile") y el juego arranca en modo offline. Pasó el 2026-12-16 a las 23:42.
  Antes de lanzar: comprobar `Logged On` al final de `logs/connection_log.txt`. Para arreglarlo:
  cerrar Steam (`steam.sh -steamdeck -shutdown` con el entorno de la sesión), volver a poner
  `WantsOfflineMode` a 0 y arrancarlo como el sistema (`systemd-run --user --collect ...
  /usr/bin/steam -steamdeck -silent`). Nunca lanzar Steam sin `-steamdeck` ni sin el entorno gráfico.

- **"Entering Story Mode" eterno con los mods del usuario** (2026-12-17, ~10 lanzamientos para
  aislarlo). Causa: `Profiles/9307AFA1/pc_settings.bin` del perfil propio de la instancia `mods`
  (`prefix/0`, del 2 dic). Con él se colgaba siempre con todos los mods; con el del perfil normal
  carga. Una carga buena reescribe el archivo, así que una copia "se arreglaba sola" tras cargar
  una vez con menos mods y despistaba la bisección. El viejo, el Majestic Upscaler (addon + `FSR/`,
  quitado a petición del usuario) y el `settings.xml` que Majestic tocó (MSAA 0, SamplingMode 3)
  están en `271590-mods/respaldo-20261217/`. Síntoma en `ScriptHookV.log`: `Creating threads` y
  ninguna línea `Launching main()` (lo normal es ~10 s después).
- **Daemon de swap del usuario** (`~/.local/bin/bc250-bg-swap.py`, unidades `bc250-bg-swap*`): mete
  launchers y ayudantes del escritorio en el cgroup `bc250-bg-swap-jail.service`
  (`MemoryHigh=384M`). Metía también `Launcher.exe` de Rockstar, y GTA5.exe **nacía dentro** (Wine
  lo crea con fork desde el launcher): casi todo el juego en swap y 15-35 FPS. El 2026-12-17, a
  petición del usuario, **solo** se sacó `Launcher.exe` (quitado de `ALWAYS_JAIL_COMM`, añadido a
  `NEVER_JAIL_COMM`); todo lo demás sigue enjaulado a propósito (el usuario quiere RAM libre).
  Original en `~/.local/bin/bc250-bg-swap.py.bak-20261217`. No cambiar nada más del daemon sin
  permiso. `scripts/bc250_unjail_gta.sh` ya no hace falta (era el arreglo temporal de pruebas).
- Al lanzar desde `bc250.py run`, no poner el texto `GTA5.exe` en el mismo comando que
  `bc250_gta.sh start`: su `pgrep -f` encuentra el propio comando y dice "GTA ya está en marcha".
- Para probar algo sin tocar sus mods, una instancia overlay de Ludora temporal sirve
  (`ludora call test_instance_create '{"app":271590,"kind":"overlay","name":"X"}'`, lanzar con
  `test_instance_launch`, borrar al terminar), pero ojo: sus archivos se suman a los mods que ya
  están en la carpeta real.
- **Escritorio GTA** instalado (2026-12-17, a petición del usuario): `~/.local/share/gta-escritorio/`
  (lanzador `gta-escritorio` + compositor), `~/.local/share/applications/gta-escritorio.desktop` y
  `~/.config/autostart/gta-escritorio.desktop`. El compositor corre como `gta-escritorio-compositor`
  (systemd --user) y el vigilante como `gta-escritorio-vigilante`. Para pruebas usar
  `~/.local/share/gta-escritorio/gta-escritorio iniciar|gta|normal|parar` con el entorno de la
  sesión; reinstalar con `scripts/bc250_install_escritorio.sh autostart` tras compilar (desinstalar:
  `... quitar`). Ya no se usa `bc250_compositor.sh` (si se arranca, chocan: misma shm).
  LocalOnline: `ui online` solo vale en su pantalla de inicio; a mitad de partida `enter`. Al
  acabar de cargar el juego a veces vuelve a poner al personaje de la historia ("player ped changed
  outside the plugin"): el vigilante reintenta `enter`. Portada de GTA desactivada en sus ajustes.
  Pinchar la portada con ydotool: activar antes la ventana (`gta-escritorio gta`) y clic lento
  (`click 0x40`, pausa, `click 0x80`). Teclas con ydotool: mantener ~0.2 s (`key 110:1`, pausa,
  `key 110:0`; `bc250_input.sh tap` es demasiado rápido para Insert). Los movimientos relativos
  no siempre caen donde se espera: hacer una captura para localizar el cursor antes de arrastrar.
  El botón Jugar solo sale del modo escritorio (`exit_desktop`); `session_active()` (barra, sin HUD,
  sin tráfico) no depende de él.
- Vista previa de la interfaz sin GTA: copiar el catálogo de la BC-250 (`debug/ui_names.txt` con
  los nombres de `0xB000` de la shm y `debug/ui_icons.bin` = `/dev/shm/gta_wayland_icons` con
  el compositor en marcha) y `python scripts/ui_preview.py frames/x.png debug/ui.png 1 "" item3`
  (compila `src/ui.cpp` con MinGW y compone las capas sobre la captura).
- Oclusión: la profundidad buena es la MSAA x8 (formato 19 = R32G8X24, ~25 usos/frame); hay
  otra 1920×1080 sin MSAA con 1 uso que no sirve. El log dice cuál se eligió.
- A veces GTA abre la portada (landing page) en vez de entrar directo: clic en STORY MODE.
- Modo escritorio por defecto = `Style=3d` (GTA como escritorio, barra de tareas tipo Windows,
  HUD oculto solo en modo escritorio). El usuario rechazó el escritorio plano con fondo
  (`Style=flat`), que queda como opción. Para probar el menú: entrar en modo escritorio, cursor
  a la esquina inferior izquierda (muchos `mousemove -60 40`) y luego `+25 -22` cae en Inicio;
  `ydotool type` escribe en el buscador e Intro (`hold/release 28`) lanza.
- Escritorio plano: ydotool mueve el raw input ~0,9:1 (la segunda tanda de un arrastre sí cuadra
  1:1); apuntar con pasos pequeños y comprobar con captura. `ydotool click 0xC0` pulsa y suelta en
  el mismo frame: el plugin lo recupera con los flags de botón de `WM_INPUT`
  (`take_raw_presses`). KWrite usa decoraciones de cliente: título = `xdg_toplevel.move`.
- Choques de teclas con sus mods: Menyoo F8 (abrir), F9 (Spooner), F11 (clone protection);
  LocalOnline F10; GTAResort F6/F7/F9; Gori Online M. Con sus mods usar `[Hotkeys]`
  `INSERT/PAGEUP/PAGEDOWN/END`. Todos leen el teclado con el callback de ScriptHookV (Menyoo
  además con GetAsyncKeyState): la subclase de ventana del plugin (`install_keyboard_capture`)
  se los oculta en modo escritorio.
- Con sus mods, tras el menú principal aparece la pantalla de LocalOnline ("Choose how to play"):
  Enter entra como su personaje (con el servidor 192.168.1.145 apagado usa la partida local).
- Menú principal de GTA (landing page): Enter no selecciona nada; hay que hacer clic en STORY MODE.
  Con ydotool: `mousemove --absolute -x 0 -y 0` y luego 100 × `mousemove -x 18 -y 10` (los
  movimientos relativos pequeños van 1:1) y `click 0xC0`. Los mods leen teclas por frame: usar
  `hold`/`release` con ~0,2 s en vez de `tap` para Enter y teclas de menú.
- En el host no hay `konsole` (es flatpak; sí `ptyxis` y `kwrite`). Para escribir en una ventana:
  `GTA_WM_TERMINAL="kwrite $PWD/debug/nota.txt" scripts/bc250_compositor.sh restart` (abre un
  documento; sin argumento KWrite muestra una bienvenida sin campo de texto).
- La partida guardada de la instancia vanilla tiene estrellas de búsqueda: Michael muere a menudo
  y reaparece en el hospital (Mount Zonah). F10 vuelve a traer la ventana.
- Tras cargar, el juego usa una cámara de transición y luego **teletransporta** al jugador: la
  colocación automática espera 6 s de estabilidad (control activo, sin fundido, cámara de juego a
  <15 m del jugador, sin saltos de >20 m).
- En modo escritorio hay que llamar a `INVALIDATE_IDLE_CAM` cada tick o GTA activa la cámara
  cinemática de inactividad y las ventanas se mueven bajo el cursor.
- Ctrl+F9/Ctrl+F10 los captura KWin (vista de ventanas): si se abre por error, Esc la cierra.
- `pkill -f "GTA5.exe"` dentro de `bc250.py run` mata la propia shell SSH (su línea de comandos
  contiene el patrón): usar `'[G]TA5\.exe'`.
- `MouseSensitivity` 0.08 ≈ 1:1 (medido: con 0.6, 40 px de ratón movían el cursor 365 px).
- Al terminar: `bc250_gta.sh stop`, `bc250_compositor.sh stop`, `bc250_input.sh stop`; no debe
  quedar nada nuestro en la carpeta del juego, en `/dev/shm` ni en `$XDG_RUNTIME_DIR`.
