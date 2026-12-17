// scene.h — instantánea de la escena que el hilo de script publica y el hilo de render
// consume. Cámara y paneles se capturan en el MISMO tick para que un panel anclado a un
// vehículo en movimiento y la cámara sean siempre coherentes entre sí.
#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>

#include "gta_wayland_ipc.h"
#include "rage_math.h"

struct PanelView {
    uint32_t slot = 0;
    uint32_t generation = 0;
    PanelBasis basis;
    bool targeted = false;
    bool focused = false;
    bool cursor_visible = false;
    float cursor_u = 0.0f;
    float cursor_v = 0.0f;
};

// Escritorio plano: rectángulos en píxeles del back buffer (esquina superior izquierda).
struct DeskWindow {
    uint32_t slot = 0;
    uint32_t generation = 0;
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    bool focused = false;
};

// Botón de la barra de tareas. slot == gtwl::kNoSlot: botón "+" (terminal nueva).
struct TaskItem {
    uint32_t slot = 0;
    uint32_t generation = 0;
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    bool focused = false;
    bool minimized = false;
    bool hovered = false;
};

struct SceneSnapshot {
    uint64_t sequence = 0;
    bool valid = false;
    bool desktop_mode = false;
    CameraBasis camera;
    float near_clip = 0.15f;  // planos de la cámara del juego (profundidad de la escena)
    float far_clip = 10000.0f;
    uint32_t panel_count = 0;
    PanelView panels[gtwl::kMaxSlots];
    bool screen_cursor_visible = false;
    float screen_cursor_x = 0.5f;
    float screen_cursor_y = 0.5f;
    // --- escritorio plano (config().desktop_flat en modo escritorio) ---
    bool flat_desktop = false;
    float taskbar_height = 0.0f;
    uint32_t desk_count = 0;
    DeskWindow desk[gtwl::kMaxSlots];  // de atrás hacia delante
    uint32_t task_count = 0;
    TaskItem task[gtwl::kMaxSlots + 1];
};

class SceneBuffer {
public:
    static SceneBuffer& instance();
    void publish(const SceneSnapshot& snap);
    // latency = cuántas instantáneas hacia atrás tomar (0 = la más reciente).
    bool get(int latency, SceneSnapshot& out);

private:
    static constexpr int kRing = 8;
    SRWLOCK lock_ = SRWLOCK_INIT;
    SceneSnapshot ring_[kRing];
    uint64_t count_ = 0;
};

// Relación de aspecto del back buffer, escrita por el hilo de render.
inline std::atomic<float> g_screen_aspect{16.0f / 9.0f};
// Tamaño del back buffer en píxeles (hilo de render -> hilo de script, escritorio plano).
inline std::atomic<uint32_t> g_screen_width{1920};
inline std::atomic<uint32_t> g_screen_height{1080};
