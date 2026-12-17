#!/usr/bin/env bash
# Arranca/para el compositor de pruebas en la BC-250 como unidad de usuario transitoria
# (sobrevive al cierre de la sesión SSH; --collect = no queda nada al pararlo).
# Uso (desde ~/gta-spatial-wm-dev): scripts/bc250_compositor.sh start|stop|restart|status [args...]
set -u
cd "$(dirname "$0")/.."
UNIT=gta-wm-test-compositor
BIN="$PWD/debug/cargo-target/release/gta-wayland-compositor"
case "${1:-status}" in
    start)
        shift
        systemd-run --user --collect --quiet --unit=$UNIT \
            --setenv=XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" --setenv=GTA_WM_XKB_LAYOUT=es \
            --setenv=GTA_WM_TERMINAL="${GTA_WM_TERMINAL:-kwrite}" --setenv=RUST_LOG="${RUST_LOG:-info}" \
            -p StandardOutput="truncate:$PWD/debug/compositor.log" -p StandardError="append:$PWD/debug/compositor.log" \
            "$BIN" "$@"
        for _ in $(seq 50); do [ -S "$XDG_RUNTIME_DIR/wayland-gta" ] && break; sleep 0.1; done
        systemctl --user is-active $UNIT ;;
    stop)
        systemctl --user stop $UNIT 2>/dev/null; systemctl --user reset-failed $UNIT 2>/dev/null
        # Espera a que la unidad desaparezca: si no, un start inmediato falla con "already loaded".
        for _ in $(seq 50); do systemctl --user status $UNIT >/dev/null 2>&1 || break; sleep 0.1; done
        echo stopped ;;
    restart) "$0" stop; shift; "$0" start "$@" ;;
    status) systemctl --user status $UNIT --no-pager 2>&1 | head -5 ;;
esac
