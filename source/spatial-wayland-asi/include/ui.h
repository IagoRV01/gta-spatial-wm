// ui.h — interfaz 2D en pantalla del modo escritorio: barra de tareas (Inicio, una entrada por
// ventana, reloj, avisos) y menú Inicio con las aplicaciones del compositor.
//
// El hilo de script dibuja por software (rectángulos propios + texto con GDI) en capas de
// píxeles y las publica; el hilo de render las sube como texturas solo cuando cambian.
#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ui {

// ---- Capas publicadas (script -> render) ----
enum LayerId { kLayerTaskbar = 0, kLayerMenu = 1, kLayerToast = 2, kLayerCount = 3 };

struct Layer {
    int x = 0, y = 0, w = 0, h = 0;   // en píxeles del back buffer
    std::vector<uint32_t> pixels;     // BGRA premultiplicado, w*h
    bool visible = false;
};

// Hilo de render: copia la capa si su versión cambió respecto a `version` (la actualiza).
// Devuelve true si hubo cambio. `visible_out` indica si debe dibujarse.
bool fetch_layer(int id, uint64_t& version, Layer& out);
bool layer_visible(int id);
bool any_visible();

// ---- Barra de tareas ----
struct TaskWindow {
    uint32_t slot = 0;
    std::wstring title;
    bool focused = false;
    bool minimized = false;
};

enum class HitKind { None, Start, Window, MenuItem, Menu, Taskbar };
struct Hit {
    HitKind kind = HitKind::None;
    int index = -1;  // slot (Window) o índice de entrada del menú (MenuItem; 0 = Terminal)
};

class Taskbar {
public:
    // Estado de entrada (lo rellena SpatialManager en cada tick).
    int screen_w = 1920, screen_h = 1080;
    bool shown = false;           // barra visible (modo escritorio)
    bool menu_open = false;
    std::wstring query;           // texto del buscador
    int scroll = 0;               // primera fila visible de la lista
    int selected = 0;             // fila seleccionada con el teclado (en la lista filtrada)
    std::vector<TaskWindow> windows;
    std::vector<std::wstring> apps;  // catálogo del compositor
    Hit hover;

    static constexpr int kHeight = 48;

    // Recalcula, redibuja (solo si algo cambió) y publica las capas.
    void update();
    Hit hit(int mx, int my) const;
    // Entradas filtradas del menú: índice 0 = Terminal (-1 como app), luego índices de `apps`.
    const std::vector<int>& filtered() const { return filtered_; }
    int visible_rows() const;
    void toast(const char* utf8, uint64_t now_ms);

private:
    struct Rect {
        int x = 0, y = 0, w = 0, h = 0;
        bool contains(int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    };
    void layout();
    void filter();
    void draw_taskbar();
    void draw_menu();
    void draw_toast();
    uint64_t state_hash() const;

    Rect bar_, start_, menu_, list_, clock_;
    std::vector<Rect> window_buttons_;
    std::vector<int> filtered_;
    std::wstring last_query_;
    size_t last_app_count_ = 0;
    uint64_t last_hash_ = 0;
    bool published_ = false;
    std::wstring toast_text_;
    uint64_t toast_until_ = 0;
    bool toast_shown_ = false;
    int clock_minute_ = -1;
};

std::wstring widen(const char* utf8);

}  // namespace ui
