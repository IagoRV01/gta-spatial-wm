#!/usr/bin/env bash
# Entrada sintética en la BC-250 con ydotool (sistema) + ydotoold como unidad transitoria de
# usuario (socket en debug/; /dev/uinput es accesible por ACL de la sesión). Nada permanente.
# Uso: scripts/bc250_input.sh start|stop|key <evdev>...|tap <evdev>|move <dx> <dy>|click [left|right]
set -u
cd "$(dirname "$0")/.."
export YDOTOOL_SOCKET="$PWD/debug/ydotool.sock"
UNIT=gta-wm-test-ydotoold
case "${1:-}" in
    start)
        systemctl --user is-active -q $UNIT && exit 0
        systemd-run --user --collect --quiet --unit=$UNIT /usr/bin/ydotoold -p "$YDOTOOL_SOCKET" -P 0600
        for _ in $(seq 30); do [ -S "$YDOTOOL_SOCKET" ] && break; sleep 0.1; done
        systemctl --user is-active $UNIT ;;
    stop) systemctl --user stop $UNIT 2>/dev/null; rm -f "$YDOTOOL_SOCKET"; echo stopped ;;
    tap) shift; for k in "$@"; do ydotool key "$k:1" "$k:0"; sleep 0.15; done ;;
    hold) ydotool key "$2:1" ;;
    release) ydotool key "$2:0" ;;
    move) ydotool mousemove -x "$2" -y "$3" ;;
    click) case "${2:-left}" in left) ydotool click 0xC0 ;; right) ydotool click 0xC1 ;; esac ;;
    wheel) ydotool mousemove -w -x 0 -y "$2" ;;
    *) sed -n '2,5p' "$0"; exit 2 ;;
esac
