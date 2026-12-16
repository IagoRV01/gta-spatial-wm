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
};

const Config& config();
void load_config(HMODULE module);
void log_line(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void close_log();
