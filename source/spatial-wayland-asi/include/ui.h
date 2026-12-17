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

// Panel de KDE Plasma del usuario (lo publica el compositor en /dev/shm/gta_wayland_panel).
struct PanelInfo {
    bool valid = false;
    int kickoff_icon = -1;  // índices en el vector de iconos (detrás de los de las apps)
    int switch_icon = -1;
    int face_icon = -1;
    bool showdesktop = true;
    bool pager = true;
    bool clock24 = true;
    bool longdate = true;
    std::vector<int> pinned;  // apps ancladas (índices del catálogo)
    std::wstring user;
};

// Entrada del gestor de tareas estilo Plasma: app anclada y/o sus ventanas abiertas.
struct PanelTask {
    int app = -1;
    std::vector<uint32_t> slots;  // ventanas de esa app
    bool pinned = false;
    bool is_switch = false;       // "Escritorio normal"
    bool active = false;
    bool all_minimized = false;
    std::wstring title;
};

// Estado de la bandeja del sistema (lo escribe el compositor en /dev/shm/gta_wayland_tray).
struct TrayInfo {
    bool valid = false;
    int volume = -1;  // 0-150 (%)
    bool muted = false;
    int net = 0;      // 0 sin conexión, 1 cable, 2 Wi-Fi
    std::wstring net_name;
    int wifi_signal = 0;
    bool bt_present = false;
    bool bt_on = false;
    std::wstring layout = L"es";
};
enum TrayItem { kTrayLayout = 0, kTrayBluetooth, kTrayNetwork, kTrayVolume, kTrayNotifications, kTrayItemCount };

enum class HitKind { None, Start, Window, MenuItem, Menu, Taskbar, Task, Pager, ShowDesktop, Section, Switch, Tray, Play };
struct Hit {
    HitKind kind = HitKind::None;
    // Window: slot. MenuItem: índice en la lista filtrada. Task: índice en tasks(). Pager y
    // Section: índice (0, 1...).
    int index = -1;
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
    // Estilo Plasma (escritorio GTA): copia del panel del usuario en vez del dock.
    bool plasma = false;
    const PanelInfo* panel = nullptr;
    int section = 0;  // menú: 0 = Favoritos, 1 = Todas las aplicaciones
    const TrayInfo* tray = nullptr;
    bool play_mode = false;  // botón "Jugar" activo
    int notifications = 0;   // avisos recibidos (insignia de la campana)
    std::wstring desktop_key = L"Insert";  // tecla del modo escritorio (se muestra al jugar)

    static constexpr int kCols = 6;
    const std::vector<PanelTask>& tasks() const { return tasks_; }
    // Filas visibles de la lista del menú estilo Kickoff (para el desplazamiento con teclado).
    int columns() const { return plasma ? 1 : kCols; }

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
    // Estilo Plasma
    void layout_plasma();
    void build_tasks();
    Hit hit_plasma(int mx, int my) const;
    void draw_plasma_panel();
    void draw_kickoff();
    void draw_plasma_tooltip();
    std::wstring clock_text(bool date) const;
    uint64_t state_hash() const;
    const Icon* icon_of(int app) const;

    Rect dock_, start_, clock_, menu_, grid_;
    std::vector<Rect> items_;  // botones de ventana (mismo orden que windows)
    // Estilo Plasma
    Rect panel_, kickoff_, show_, pclock_, search_, list_, sidebar_, footer_switch_;
    Rect pager_[2];
    Rect play_;
    Rect tray_rects_[kTrayItemCount];
    Rect sections_[2];
    std::vector<Rect> task_rects_;
    std::vector<PanelTask> tasks_;
    std::vector<int> filtered_;
    std::wstring last_query_;
    size_t last_app_count_ = 0;
    uint32_t last_generation_ = 0;
    int last_section_ = -1;
    bool last_plasma_ = false;
    uint64_t last_hash_ = 0;
    bool published_ = false;
    std::wstring toast_text_;
    uint64_t toast_until_ = 0;
    bool toast_shown_ = false;
    int clock_minute_ = -1;
};

std::wstring widen(const char* utf8);

}  // namespace ui
