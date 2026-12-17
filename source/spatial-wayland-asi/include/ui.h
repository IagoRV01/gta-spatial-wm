// ui.h — interfaz 2D en pantalla del modo escritorio: dock flotante (Inicio + una entrada por
// ventana con su icono), reloj, avisos, tooltip y menú Inicio en cuadrícula con buscador.
//
// El hilo de script dibuja por software (formas propias + texto con GDI + iconos que rasteriza
// el compositor) en capas de píxeles y las publica; el render las sube solo cuando cambian.
#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ui {

// ---- Capas publicadas (script -> render) ----
enum LayerId { kLayerDock = 0, kLayerClock, kLayerMenu, kLayerToast, kLayerTooltip, kLayerCount };

struct Layer {
    int x = 0, y = 0, w = 0, h = 0;   // en píxeles del back buffer
    std::vector<uint32_t> pixels;     // BGRA premultiplicado, w*h
    bool visible = false;
};

// Hilo de render: copia la capa si su versión cambió respecto a `version` (la actualiza).
bool fetch_layer(int id, uint64_t& version, Layer& out);
bool layer_visible(int id);

// Icono de aplicación: kIconSize² píxeles BGRA premultiplicados (vacío = sin icono).
constexpr int kIconSize = 48;
using Icon = std::vector<uint32_t>;

struct TaskWindow {
    uint32_t slot = 0;
    std::wstring title;
    int app = -1;  // índice del catálogo (para el icono)
    bool focused = false;
    bool minimized = false;
};

enum class HitKind { None, Start, Window, MenuItem, Menu, Taskbar };
struct Hit {
    HitKind kind = HitKind::None;
    int index = -1;  // slot (Window) o índice en la lista filtrada (MenuItem; -1 en la lista = Terminal)
};

class Taskbar {
public:
    // Estado de entrada (lo rellena SpatialManager en cada tick).
    int screen_w = 1920, screen_h = 1080;
    bool shown = false;
    bool menu_open = false;
    std::wstring query;
    int scroll = 0;     // primera fila visible de la cuadrícula
    int selected = 0;   // entrada seleccionada con el teclado (lista filtrada)
    std::vector<TaskWindow> windows;
    const std::vector<std::wstring>* apps = nullptr;
    const std::vector<Icon>* icons = nullptr;  // mismo índice que apps
    uint32_t apps_generation = 0;
    Hit hover;

    static constexpr int kCols = 6;

    void update();
    Hit hit(int mx, int my) const;
    // Lista filtrada: -1 = Terminal, el resto índices de `apps`.
    const std::vector<int>& filtered() const { return filtered_; }
    void toast(const char* utf8, uint64_t now_ms);

private:
    struct Rect {
        int x = 0, y = 0, w = 0, h = 0;
        bool contains(int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    };
    void layout();
    void filter();
    int visible_rows() const;
    void draw_dock();
    void draw_clock();
    void draw_menu();
    void draw_toast();
    void draw_tooltip();
    uint64_t state_hash() const;
    const Icon* icon_of(int app) const;

    Rect dock_, start_, clock_, menu_, grid_;
    std::vector<Rect> items_;  // botones de ventana (mismo orden que windows)
    std::vector<int> filtered_;
    std::wstring last_query_;
    size_t last_app_count_ = 0;
    uint32_t last_generation_ = 0;
    uint64_t last_hash_ = 0;
    bool published_ = false;
    std::wstring toast_text_;
    uint64_t toast_until_ = 0;
    bool toast_shown_ = false;
    int clock_minute_ = -1;
};

std::wstring widen(const char* utf8);

}  // namespace ui
