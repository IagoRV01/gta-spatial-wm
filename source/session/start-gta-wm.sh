#!/usr/bin/env bash
# start-gta-wm.sh — arranca el compositor Wayland espacial y GTA V dentro de gamescope.
#
# Modos:
#   --session          sesión completa desde el gestor de inicio (gamescope en DRM/KMS).
#                      Es lo que usa /usr/share/wayland-sessions/gta5-spatial.desktop.
#   --nested           gamescope en una ventana dentro de tu escritorio actual.
#   --compositor-only  solo arranca gta-wayland-compositor en segundo plano y sale
#                      (útil si lanzas GTA desde tu Steam de escritorio).
#   (sin argumentos)   --session si no hay escritorio gráfico, --nested si lo hay.
#
# Variables (todas opcionales):
#   GTA_WM_WIDTH / GTA_WM_HEIGHT / GTA_WM_REFRESH   resolución y Hz de gamescope (1920x1080@60)
#   GTA_APPID              271590 = GTA V Legacy (DX11). Enhanced (3240220) es DX12: NO compatible.
#   GTA_WM_TERMINAL        terminal que abre F10 (foot)
#   GTA_WM_XKB_LAYOUT      distribución de teclado para las apps (es)
#   GTA_WM_COMPOSITOR      ruta al binario gta-wayland-compositor
#   GTA_WM_KEEP_COMPOSITOR 1 = no cerrar el compositor al terminar la sesión
#   GTA_WM_GAMESCOPE_ARGS  argumentos extra para gamescope
#   GTA_WM_NO_AUTOLAUNCH   1 = abrir Steam (Big Picture) sin lanzar GTA automáticamente
set -euo pipefail

usage() {
    awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "$0"
}

MODE=auto
for arg in "$@"; do
    case "$arg" in
        --session) MODE=session ;;
        --nested) MODE=nested ;;
        --compositor-only) MODE=compositor-only ;;
        -h | --help) usage; exit 0 ;;
        *) echo "Argumento desconocido: $arg (usa --help)" >&2; exit 2 ;;
    esac
done

: "${GTA_WM_WIDTH:=1920}"
: "${GTA_WM_HEIGHT:=1080}"
: "${GTA_WM_REFRESH:=60}"
: "${GTA_APPID:=271590}"
: "${GTA_WM_TERMINAL:=foot}"
: "${GTA_WM_XKB_LAYOUT:=es}"
: "${GTA_WM_KEEP_COMPOSITOR:=0}"
: "${GTA_WM_GAMESCOPE_ARGS:=}"
: "${GTA_WM_NO_AUTOLAUNCH:=0}"

STATE_DIR="${XDG_STATE_HOME:-$HOME/.local/state}/gta-spatial-wm"
mkdir -p "$STATE_DIR"
LOG="$STATE_DIR/session.log"
COMPOSITOR_LOG="$STATE_DIR/compositor.log"

log() { printf '[%(%H:%M:%S)T] %s\n' -1 "$*" | tee -a "$LOG" >&2; }
die() { log "ERROR: $*"; exit 1; }

if [[ -z "${XDG_RUNTIME_DIR:-}" ]]; then
    export XDG_RUNTIME_DIR="/run/user/$(id -u)"
fi
[[ -d "$XDG_RUNTIME_DIR" ]] || die "XDG_RUNTIME_DIR=$XDG_RUNTIME_DIR no existe"

if [[ "$MODE" == auto ]]; then
    if [[ -n "${WAYLAND_DISPLAY:-}" || -n "${DISPLAY:-}" ]]; then MODE=nested; else MODE=session; fi
fi
log "Modo: $MODE"

# ---------------------------------------------------------------------------------------
# Compositor
# ---------------------------------------------------------------------------------------
COMPOSITOR="${GTA_WM_COMPOSITOR:-}"
if [[ -z "$COMPOSITOR" ]]; then
    COMPOSITOR="$(command -v gta-wayland-compositor || true)"
fi
if [[ -z "$COMPOSITOR" && -x "$HOME/.local/bin/gta-wayland-compositor" ]]; then
    COMPOSITOR="$HOME/.local/bin/gta-wayland-compositor"
fi
[[ -n "$COMPOSITOR" && -x "$COMPOSITOR" ]] || die "No se encuentra gta-wayland-compositor (instálalo en ~/.local/bin o define GTA_WM_COMPOSITOR)"

# /proc/PID/comm se trunca a 15 caracteres: "gta-wayland-com".
compositor_pid() { pgrep -u "$(id -u)" -x 'gta-wayland-com' | head -n1 || true; }

STARTED_COMPOSITOR=0
start_compositor() {
    local pid
    pid="$(compositor_pid)"
    if [[ -n "$pid" ]]; then
        log "gta-wayland-compositor ya está en marcha (pid $pid): se reutiliza con sus aplicaciones"
        return
    fi
    log "Arrancando $COMPOSITOR (registro: $COMPOSITOR_LOG)"
    # El compositor no debe ser hijo de gamescope/Steam ni de esta terminal: así sobrevive a
    # cierres y reinicios de GTA V conservando todas las aplicaciones abiertas. Con systemd
    # se lanza como unidad de usuario transitoria (--collect: no deja nada al terminar);
    # setsid solo no basta, porque logind mata el scope de la sesión (p. ej. SSH) al salir.
    if command -v systemd-run >/dev/null && systemctl --user show-environment >/dev/null 2>&1; then
        systemd-run --user --collect --quiet --unit="gta-wayland-compositor-$$" \
            --setenv=XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" \
            --setenv=GTA_WM_TERMINAL="$GTA_WM_TERMINAL" --setenv=GTA_WM_XKB_LAYOUT="$GTA_WM_XKB_LAYOUT" \
            --setenv=RUST_LOG="${RUST_LOG:-info}" \
            -p StandardOutput="append:$COMPOSITOR_LOG" -p StandardError="append:$COMPOSITOR_LOG" \
            "$COMPOSITOR" --refresh "$GTA_WM_REFRESH"
    else
        GTA_WM_TERMINAL="$GTA_WM_TERMINAL" GTA_WM_XKB_LAYOUT="$GTA_WM_XKB_LAYOUT" \
            setsid -f "$COMPOSITOR" --refresh "$GTA_WM_REFRESH" >>"$COMPOSITOR_LOG" 2>&1 </dev/null
    fi
    for _ in $(seq 1 100); do
        if [[ -S "$XDG_RUNTIME_DIR/wayland-gta" && -f /dev/shm/gta_wayland_ipc ]]; then
            STARTED_COMPOSITOR=1
            log "Compositor listo: WAYLAND_DISPLAY=wayland-gta, /dev/shm/gta_wayland_ipc"
            return
        fi
        sleep 0.1
    done
    die "El compositor no arrancó; revisa $COMPOSITOR_LOG"
}

cleanup() {
    if [[ "$STARTED_COMPOSITOR" == 1 && "$GTA_WM_KEEP_COMPOSITOR" != 1 && "$MODE" != compositor-only ]]; then
        local pid
        pid="$(compositor_pid)"
        if [[ -n "$pid" ]]; then
            log "Fin de la sesión: cerrando el compositor (pid $pid)"
            kill "$pid" 2>/dev/null || true
        fi
    fi
}
trap cleanup EXIT

start_compositor

if [[ "$MODE" == compositor-only ]]; then
    log "Listo. Lanza GTA V desde Steam con las opciones indicadas en README.md"
    trap - EXIT
    exit 0
fi

# ---------------------------------------------------------------------------------------
# gamescope + Steam + GTA V
# ---------------------------------------------------------------------------------------
command -v gamescope >/dev/null || die "gamescope no está instalado"
command -v steam >/dev/null || die "steam no está instalado"

# ScriptHookV usa dinput8.dll como cargador ASI: Wine debe preferir la DLL nativa.
export WINEDLLOVERRIDES="dinput8=n,b${WINEDLLOVERRIDES:+;$WINEDLLOVERRIDES}"

STEAM_ARGS=(-gamepadui)
if [[ "$GTA_WM_NO_AUTOLAUNCH" != 1 ]]; then
    STEAM_ARGS+=(-applaunch "$GTA_APPID" -nobattleye)
fi

GAMESCOPE_ARGS=(-W "$GTA_WM_WIDTH" -H "$GTA_WM_HEIGHT" -w "$GTA_WM_WIDTH" -h "$GTA_WM_HEIGHT"
                -r "$GTA_WM_REFRESH" -e)
if [[ "$MODE" == session ]]; then
    GAMESCOPE_ARGS+=(-f)
else
    if pgrep -u "$(id -u)" -x steam >/dev/null; then
        log "AVISO: Steam ya está abierto fuera de gamescope; el juego se abriría en ese Steam."
        log "       Cierra Steam o usa en las opciones de lanzamiento de GTA V:"
        log "       WINEDLLOVERRIDES=\"dinput8=n,b\" gamescope -W $GTA_WM_WIDTH -H $GTA_WM_HEIGHT -f -- %command% -nobattleye"
        exit 1
    fi
fi
# shellcheck disable=SC2206
[[ -n "$GTA_WM_GAMESCOPE_ARGS" ]] && GAMESCOPE_ARGS+=($GTA_WM_GAMESCOPE_ARGS)

log "gamescope ${GAMESCOPE_ARGS[*]} -- steam ${STEAM_ARGS[*]}"
set +e
gamescope "${GAMESCOPE_ARGS[@]}" -- steam "${STEAM_ARGS[@]}" >>"$LOG" 2>&1
STATUS=$?
set -e
log "gamescope terminó con código $STATUS"
exit "$STATUS"
