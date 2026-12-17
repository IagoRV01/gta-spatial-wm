// config.h — configuración (SpatialWayland.ini junto al .asi) y registro en SpatialWayland.log.
#pragma once

#include <windows.h>

struct Config {
    // Frames de retraso entre el hilo de script (cámara) y el hilo de render (Present).
    // Si los paneles "flotan" o tiemblan al girar la cámara, prueba 0, 1 o 2.
    int camera_latency_frames = 1;
    // Fracción de pantalla por unidad de INPUT_LOOK. 0.08 ≈ 1:1 con el ratón (medido en la
    // BC-250 con la sensibilidad de ratón por defecto de GTA).
    float mouse_sensitivity = 0.08f;
    float default_width_m = 1.6f;     // ancho inicial del plano en metros
    float spawn_distance_m = 2.5f;    // distancia frente al jugador (F10)
    float spawn_height_m = 0.45f;     // altura sobre las coordenadas del ped
    float opacity = 1.0f;             // opacidad global de los paneles
    float cursor_scale = 1.0f;        // tamaño del cursor virtual
    float max_ray_distance_m = 250.0f;
    bool notifications = true;
    // Teclas rápidas (códigos VK de Windows), sección [Hotkeys] del .ini. Configurables porque
    // otros mods suelen usar F9/F10 (p. ej. Menyoo Spooner = F9, LocalOnline = F10).
    unsigned key_desktop = 0x78;  // F9: modo escritorio / juego (Shift = cerrar ventana)
    unsigned key_summon = 0x79;   // F10: traer ventana / abrir terminal (Shift = terminal nueva)
    unsigned key_scale = 0x7A;    // F11 mantenida + rueda: escala (Shift = resolución)
    unsigned key_anchor = 0x7B;   // F12: anclar / desanclar
    unsigned key_start = 0x5D;    // tecla Menú (APPS): menú Inicio de la barra de tareas (Windows lo captura KDE)
    char key_desktop_name[16] = "F9";
    // [Desktop]: aspecto del modo escritorio.
    // Style=3d (por defecto): GTA es el escritorio; las ventanas son paneles en el mundo y abajo
    // hay una barra de tareas con menú Inicio. Style=flat: escritorio 2D que tapa el juego.
    bool desktop_flat = false;
    // HideHud=1: oculta el HUD de GTA (radar, avisos, ayudas) mientras dura el modo escritorio.
    bool hide_hud = true;
    // [World]: Occlusion=1 — el mundo de GTA tapa las ventanas (profundidad de la escena).
    // Bezel=1 — marco oscuro alrededor de cada ventana, como una pantalla o cartel del juego.
    bool occlusion = true;
    bool bezel = true;
    // Escritorio GTA (lo lanza gta-escritorio, que deja SpatialWayland.escritorio junto al .asi):
    // barra de tareas siempre visible, sin HUD de GTA y, por defecto, sin coches de NPCs.
    bool desktop_session = false;
    bool taskbar_plasma = false;  // [Desktop] Taskbar=plasma (copia del panel de KDE) | dock
    bool traffic = true;          // [World] Traffic=0: sin coches de NPCs
    // Wallpaper=auto (fondo de KDE Plasma de la pantalla principal), none (degradado) o una
    // ruta de imagen PNG/JPEG/BMP (Windows o Z:\ruta\linux).
    char wallpaper[MAX_PATH] = "auto";
};

const Config& config();
void load_config(HMODULE module);
void log_line(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void close_log();
