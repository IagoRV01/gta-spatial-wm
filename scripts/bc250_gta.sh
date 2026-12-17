#!/usr/bin/env bash
# Control de GTA V en la BC-250 para pruebas (ejecutar desde ~/gta-spatial-wm-dev).
#
# Desde el 2026-12-17 los mods del usuario (y SpatialWayland) están instalados en la carpeta real
# del juego y su partida/ajustes con mods en Documents/Rockstar Games/GTA V: el botón Jugar de
# Steam abre GTA con mods. Ya no hay instancias de Ludora.
#
#   update      copia target/SpatialWayland.asi (+ .ini si falta) a la carpeta del juego
#   remove      quita SpatialWayland.asi/.ini/.log de la carpeta del juego
#   start       lanza GTA V como el botón Jugar de Steam (ludora launch_game)
#   stop        cierra GTA V
#   wait-ingame [s]  espera a que ScriptHookV lance los scripts (partida cargada)
#   status      procesos y últimas líneas de los logs
#   log [n]     últimas n líneas de SpatialWayland.log
#   shot <archivo.png>  captura de pantalla (spectacle, sin ventana ni notificación)
set -u
cd "$(dirname "$0")/.."
LUDORA="$HOME/ludora/ludora"
G="$HOME/.local/share/Steam/steamapps/common/Grand Theft Auto V"
# Entorno de la sesión gráfica (como ~/gta.sh): Steam necesita DISPLAY/XAUTHORITY/DBUS.
export XAUTHORITY="$(ls -t /run/user/1000/xauth_* 2>/dev/null | head -1)" DISPLAY=:0 WAYLAND_DISPLAY=wayland-0 \
       XDG_RUNTIME_DIR=/run/user/1000 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus
# OJO: no poner el texto del ejecutable en el mismo comando que "start" (pgrep -f lo encontraría).
running() { pgrep -f '[G]TA5\.exe' >/dev/null; }
logfile() { echo "$G/SpatialWayland.log"; }

case "${1:-status}" in
    update)
        running && { echo "GTA abierto: usa stop primero"; exit 1; }
        cp target/SpatialWayland.asi "$G/"
        [ -f "$G/SpatialWayland.ini" ] || cp source/spatial-wayland-asi/SpatialWayland.ini "$G/"
        rm -f "$G/SpatialWayland.log"
        ls "$G" | grep -iE "spatial|scripthook|dinput" ;;
    remove)
        running && { echo "GTA abierto: usa stop primero"; exit 1; }
        rm -f "$G/SpatialWayland.asi" "$G/SpatialWayland.ini" "$G/SpatialWayland.log"
        ls "$G" | grep -i spatial || echo "sin archivos de SpatialWayland" ;;
    start)
        running && { echo "GTA ya está en marcha"; exit 0; }
        "$LUDORA" launch_game 271590 wait_seconds=30 2>&1 | grep -E '"launched"' | head -1 ;;
    stop)
        "$LUDORA" stop_game 271590 >/dev/null 2>&1
        for _ in $(seq 30); do running || break; sleep 2; done
        bash "$HOME/shmclean.sh" 2>/dev/null | tail -1
        running && echo "AÚN EN MARCHA" || echo "GTA cerrado" ;;
    wait-ingame)
        limit="${2:-120}"; t=0
        while [ $t -lt "$limit" ]; do
            grep -q "Launching main() for 'SpatialWayland.asi'" "$G/ScriptHookV.log" 2>/dev/null && break
            sleep 5; t=$((t + 5))
        done
        echo "t=${t}s"; tail -1 "$G/ScriptHookV.log" 2>/dev/null ;;
    status)
        pgrep -af '[G]TA5\.exe' | cut -c1-100
        echo "--- ScriptHookV.log"; tail -2 "$G/ScriptHookV.log" 2>/dev/null
        echo "--- SpatialWayland.log"; grep -v "render:" "$(logfile)" 2>/dev/null | tail -6 ;;
    log) tail -"${2:-15}" "$(logfile)" ;;
    shot) WAYLAND_DISPLAY=wayland-0 spectacle -b -n -f -o "$PWD/$2" 2>/dev/null; ls -la "$2" ;;
    *) sed -n '2,20p' "$0"; exit 2 ;;
esac
