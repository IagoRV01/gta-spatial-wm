#!/usr/bin/env bash
# Control de GTA V en la BC-250 para pruebas (ejecutar desde ~/gta-spatial-wm-dev).
#
# Usa la instancia overlay de Ludora "spatialwayland" (~/ludora/ludora): solo ScriptHookV.dll,
# dinput8.dll y nuestro plugin. Ludora los mete en la carpeta del juego al lanzar y su vigilante
# los saca al cerrar, así que la instalación de Steam queda siempre vanilla y los mods del
# usuario (instancia "mods") no se tocan.
#
# GTA_INSTANCE=mods usa la instancia de mods del usuario (solo con su permiso; "remove" la deja
# como estaba).
#
#   update      copia target/SpatialWayland.asi (+ .ini si falta) a la instancia
#   remove      quita SpatialWayland.asi/.ini/.log de la instancia
#   start       lanza GTA V con la instancia (Steam, como el botón Jugar)
#   stop        cierra GTA V y espera a que Ludora restaure la instalación vanilla
#   wait-ingame [s]  espera a que ScriptHookV lance nuestro script (partida cargada)
#   status      instancia, procesos y últimas líneas de los logs
#   log [n]     últimas n líneas de SpatialWayland.log
#   shot <archivo.png>  captura de pantalla (spectacle, sin ventana ni notificación)
set -u
cd "$(dirname "$0")/.."
LUDORA="$HOME/ludora/ludora"
NAME="${GTA_INSTANCE:-spatialwayland}"
INST="$HOME/.local/share/Steam/ludora_instances/271590-$NAME/files"
G="$HOME/.local/share/Steam/steamapps/common/Grand Theft Auto V"
# Entorno de la sesión gráfica (como ~/gta.sh): Steam necesita DISPLAY/XAUTHORITY/DBUS.
export XAUTHORITY="$(ls -t /run/user/1000/xauth_* 2>/dev/null | head -1)" DISPLAY=:0 WAYLAND_DISPLAY=wayland-0 \
       XDG_RUNTIME_DIR=/run/user/1000 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus
running() { pgrep -f '[G]TA5\.exe' >/dev/null; }
applied() { "$LUDORA" test_instance_list 2>/dev/null | grep -A9 "\"name\": \"$NAME\"" | grep -q '"applied": true'; }
# El log vive en el juego mientras la instancia está aplicada y en la instancia después.
logfile() { if [ -f "$G/SpatialWayland.log" ]; then echo "$G/SpatialWayland.log"; else echo "$INST/SpatialWayland.log"; fi; }

case "${1:-status}" in
    update)
        applied && { echo "instancia aplicada (GTA abierto): usa stop primero"; exit 1; }
        [ -d "$INST" ] || "$LUDORA" test_instance_create 271590 kind=overlay name=$NAME >/dev/null
        cp target/SpatialWayland.asi "$INST/"
        [ -f "$INST/SpatialWayland.ini" ] || cp source/spatial-wayland-asi/SpatialWayland.ini "$INST/"
        rm -f "$INST/SpatialWayland.log"
        ls "$INST" | grep -iE "spatial|scripthook|dinput" ;;
    remove)
        applied && { echo "instancia aplicada (GTA abierto): usa stop primero"; exit 1; }
        rm -f "$INST/SpatialWayland.asi" "$INST/SpatialWayland.ini" "$INST/SpatialWayland.log"
        ls "$INST" | grep -i spatial || echo "sin archivos de SpatialWayland en $NAME" ;;
    start)
        running && { echo "GTA ya está en marcha"; exit 0; }
        "$LUDORA" test_instance_launch 271590 name=$NAME wait_seconds=60 2>&1 | grep -E '"launched"|"applied":' | head -2 ;;
    stop)
        "$LUDORA" test_instance_stop 271590 name=$NAME >/dev/null 2>&1
        for _ in $(seq 60); do applied || break; sleep 2; done
        applied && "$LUDORA" test_instance_restore 271590 name=$NAME >/dev/null 2>&1
        bash "$HOME/shmclean.sh" 2>/dev/null | tail -1
        running && echo "AÚN EN MARCHA" || echo "GTA cerrado, instalación vanilla" ;;
    wait-ingame)
        limit="${2:-120}"; t=0
        while [ $t -lt "$limit" ]; do
            grep -q "Launching main() for 'SpatialWayland.asi'" "$G/ScriptHookV.log" 2>/dev/null && break
            sleep 5; t=$((t + 5))
        done
        echo "t=${t}s"; tail -1 "$G/ScriptHookV.log" 2>/dev/null ;;
    status)
        "$LUDORA" test_instance_list 2>/dev/null | grep -A9 "\"name\": \"$NAME\"" | grep -E '"running"|"applied"'
        pgrep -af '[G]TA5\.exe' | cut -c1-100
        echo "--- ScriptHookV.log"; tail -2 "$G/ScriptHookV.log" 2>/dev/null
        echo "--- SpatialWayland.log"; grep -v "render:" "$(logfile)" 2>/dev/null | tail -6 ;;
    log) tail -"${2:-15}" "$(logfile)" ;;
    shot) WAYLAND_DISPLAY=wayland-0 spectacle -b -n -f -o "$PWD/$2" 2>/dev/null; ls -la "$2" ;;
    *) sed -n '2,20p' "$0"; exit 2 ;;
esac
