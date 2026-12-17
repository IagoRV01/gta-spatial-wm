#!/usr/bin/env bash
# Instala el "Escritorio GTA" en la BC-250 (ejecutar desde ~/gta-spatial-wm-dev tras compilar):
#   ~/.local/share/gta-escritorio/{gta-escritorio, gta-wayland-compositor}
#   ~/.local/share/applications/gta-escritorio.desktop   (menú: "Escritorio GTA")
#   ~/.config/autostart/gta-escritorio.desktop           (al iniciar sesión, si se pasa "autostart")
# Desinstalar: scripts/bc250_install_escritorio.sh quitar
set -eu
cd "$(dirname "$0")/.."
D="$HOME/.local/share/gta-escritorio"
APP="$HOME/.local/share/applications/gta-escritorio.desktop"
AUTO="$HOME/.config/autostart/gta-escritorio.desktop"
if [ "${1:-}" = quitar ]; then
    systemctl --user stop gta-escritorio-compositor gta-escritorio-vigilante 2>/dev/null || true
    "$D/gta-escritorio" restaurar 2>/dev/null || true
    rm -rf "$D" "$APP" "$AUTO"
    echo "desinstalado"; exit 0
fi
mkdir -p "$D" "$(dirname "$APP")" "$(dirname "$AUTO")"
install -m 755 scripts/user/gta-escritorio "$D/gta-escritorio"
# El binario puede estar en uso: copia y renombrado atómico.
cp debug/cargo-target/release/gta-wayland-compositor "$D/.gta-wayland-compositor.nuevo"
mv -f "$D/.gta-wayland-compositor.nuevo" "$D/gta-wayland-compositor"
# Si ya corría, reinícialo para usar el binario nuevo (GTA se reconecta solo).
systemctl --user try-restart gta-escritorio-compositor 2>/dev/null || true
cat > "$APP" <<DESK
[Desktop Entry]
Type=Application
Name=Escritorio GTA
Comment=GTA V como escritorio (ventanas en el mundo, barra de tareas como la de KDE)
Exec=$D/gta-escritorio gta
Icon=steam_icon_271590
Categories=Game;
DESK
if [ "${1:-}" = autostart ]; then
    cat > "$AUTO" <<DESK
[Desktop Entry]
Type=Application
Name=Escritorio GTA
Exec=$D/gta-escritorio iniciar
X-KDE-autostart-phase=2
DESK
fi
ls -la "$D"; ls "$APP" "$AUTO" 2>/dev/null
