#!/usr/bin/env bash
# Prueba temporal: saca GTA5.exe del cgroup bc250-bg-swap-jail (MemoryHigh=384M) en cuanto nace.
# GTA nace dentro porque Wine lo crea con fork() desde Launcher.exe, que el daemon del usuario
# (~/.local/bin/bc250-bg-swap.py) mete en la jaula. Lo devuelve al scope de Steam del juego.
# No cambia nada permanente: solo vigila durante <segundos> (por defecto 600) y termina.
# Uso: scripts/bc250_unjail_gta.sh [segundos]   (lanzar ANTES de bc250_gta.sh start)
end=$(( $(date +%s) + ${1:-600} ))
JAIL=bc250-bg-swap-jail.service
while [ "$(date +%s)" -lt $end ]; do
    for p in $(pgrep -f '[G]TA5\.exe'); do
        cg=$(cut -d: -f3 /proc/$p/cgroup 2>/dev/null)
        case "$cg" in *"$JAIL"*)
            a=$(pgrep -f 'pv-adverb' | head -1)
            dst=$(cut -d: -f3 /proc/$a/cgroup 2>/dev/null)
            [ -n "$dst" ] && echo $p > "/sys/fs/cgroup$dst/cgroup.procs" 2>/dev/null &&
                echo "$(date +%T) GTA5.exe $p -> ${dst##*/}" ;;
        esac
    done
    sleep 0.2
done
