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
python scripts/bc250.py run 'scripts/bc250_compositor.sh restart'   # compositor de pruebas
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
  (Wine lo ve como `S:\steamapps\...`). Steam corre en segundo plano (`bazzite-steam -silent`).
- La carpeta del juego tiene mods del usuario (ScriptHookV, Menyoo, ReShade, GoriOnline,
  LocalOnline…). **No tocar ni borrar nada que no sea nuestro.** `~/gta-instancias/gta-instancia.sh`
  (del usuario) trata cualquier archivo no vanilla como mod.
- Lanzar: `steam steam://rungameid/271590` (`-nobattleye` ya está en `args.txt`).
- Nuestros archivos en el juego (`SpatialWayland.asi`, `.ini`, `.log`) se retiran al terminar
  cada sesión de pruebas.
