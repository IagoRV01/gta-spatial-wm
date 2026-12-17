// spatial_manager.h — lógica del hilo de script de ScriptHookV: cámara, colocación de
// ventanas en el mundo, raycasting, modo escritorio y teclas F9–F12.
#pragma once

#include <cstdint>

#include "gta_wayland_ipc.h"
#include "rage_math.h"
#include "scene.h"
#include "ui.h"

#include <string>
#include <vector>

struct PanelState {
    bool active = false;      // el slot tiene una ventana
    bool mapped = false;      // hay contenido publicado
    uint32_t generation = 0;
    bool placed = false;
    bool anchored = false;
    int anchor_entity = 0;
    Vec3 pos;                 // centro en el mundo (si no está anclada)
    float yaw_deg = 0.0f;     // orientación de la normal (hacia el espectador)
    float pitch_deg = 0.0f;
    float width_m = 1.6f;
    Vec3 local_offset;        // si está anclada: offset en la base de la entidad
    float local_yaw_deg = 0.0f;
    float local_pitch_deg = 0.0f;
    uint32_t pixel_width = 0;
    uint32_t pixel_height = 0;
    char title[96] = {};
    PanelBasis basis;
    bool basis_valid = false;
    // --- escritorio plano ---
    bool desk_placed = false;
    float desk_cx = 0.0f;       // centro en píxeles del back buffer
    float desk_cy = 0.0f;
    float desk_scale = 1.0f;    // escala elegida (1 = resolución nativa)
    bool minimized = false;
    bool maximized = false;     // según el compositor (xdg_toplevel maximizada)
    bool pending_focus = false; // ventana nueva abierta desde el escritorio: darle el foco
    // Peticiones del cliente (contadores del IPC) y su estado pendiente.
    uint32_t move_serial = 0;
    uint32_t resize_serial = 0;
    uint32_t minimize_serial = 0;
    bool want_move = false;
    bool want_minimize = false;
    uint32_t want_resize_edges = 0;
    int app_index = -1;
    bool rescale_pending = false;  // al cambiar maximizada: el tamaño físico sigue a los píxeles  // aplicación del catálogo (icono de la barra de tareas)
};

class SpatialManager {
public:
    static SpatialManager& instance();
    [[noreturn]] void run();

private:
    struct Hit {
        int slot = -1;
        float t = 0.0f;
        float u = 0.0f;
        float v = 0.0f;
    };
    struct EntityFrame {
        Vec3 pos, right, forward, up;
    };
    // Copia de un slot tomada bajo el bloqueo IPC; se procesa después sin bloqueo.
    struct SlotSample {
        uint32_t state = 0;
        uint32_t generation = 0;
        bool meta_ok = false;
        uint32_t width = 0;
        uint32_t height = 0;
        char title[96] = {};
        uint32_t placement_generation = 0;
        uint32_t placement_flags = 0;
        float pos[3] = {};
        float yaw_deg = 0.0f;
        float pitch_deg = 0.0f;
        float width_m = 0.0f;
        uint32_t flags = 0;
        uint32_t move_serial = 0;
        uint32_t resize_serial = 0;
        uint32_t resize_edges = 0;
        uint32_t minimize_serial = 0;
        uint32_t app_index = 0xFFFFFFFFu;
    };
    // Rectángulo de una ventana en el escritorio plano (píxeles) y su escala efectiva.
    struct DeskRect {
        float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
        float scale = 1.0f;
    };
    enum class WmDrag { None, Move, Resize };

    SpatialManager() = default;
    void tick();
    void read_camera();
    void read_player();
    void sample_slots(uint8_t* base, SlotSample* out);
    void apply_samples(const SlotSample* samples);
    void restore_placement(uint32_t index, const SlotSample& s);
    void save_placement(uint32_t index);
    void place_in_front(uint32_t index);
    void update_transforms();
    void compute_basis(uint32_t index);
    bool entity_frame(int entity, EntityFrame& out) const;
    Hit raycast(Vec3 origin, Vec3 dir, int only_slot, bool clamp) const;
    void handle_hotkeys(uint32_t hotkeys);
    void handle_scaling();
    void handle_desktop();
    void move_cursor(float aspect);
    void enter_desktop();
    void exit_desktop(bool announce);
    void toggle_anchor(uint32_t index);
    void on_slot_closed(uint32_t index);
    int active_slot() const;
    int wheel_steps() const;  // + = rueda hacia abajo
    void publish_snapshot();
    // Escritorio plano
    void handle_flat_desktop();
    DeskRect desk_rect(uint32_t index) const;
    void desk_place_new(uint32_t index);
    void desk_clamp(uint32_t index);
    void sync_z_order();
    void raise(int slot);
    int top_visible(int exclude = -1) const;
    void desk_focus(int slot);
    int desk_hit(float mx, float my, float& u, float& v) const;
    void build_taskbar(TaskItem* items, uint32_t& count) const;
    int task_hit(float mx, float my) const;
    void taskbar_click(int item);
    void start_wm_drag(int slot, WmDrag kind, uint32_t edges, float mx, float my);
    void publish_work_area();
    // Modo escritorio 3D: barra de tareas y menú Inicio
    void ui_click(const ui::Hit& hit, int button);
    void open_menu();
    void close_menu();
    void handle_menu_keys();
    void focus_3d(int slot);
    bool in_view(uint32_t index) const;
    void read_apps();
    void update_taskbar();
    // Mover ventanas en el mundo desde el modo escritorio (barra de título o Alt+arrastrar)
    void start_drag3d(int slot, float aspect);
    void start_resize3d(int slot, uint32_t edges, float aspect, uint32_t button_mask = 1u);
    void update_resize3d(float aspect, uint32_t held);
    void world_tick();
    void read_panel();
    void switch_to_normal();
    void toggle_show_desktop();
    void task_click(int index, int button);
    void toggle_play_mode();
    void read_tray();
    // Escritorio GTA activo: barra fija, sin HUD ni tráfico (también al pulsar "Jugar").
    bool session_active() const;
    void update_drag3d(float aspect, uint32_t held);
    void notify(const char* fmt, ...) __attribute__((format(printf, 2, 3)));

    PanelState panels_[gtwl::kMaxSlots];
    CameraBasis camera_{};
    float near_clip_ = 0.15f;
    float far_clip_ = 10000.0f;
    int ped_ = 0;
    int vehicle_ = 0;
    bool in_vehicle_ = false;
    // Partida estable (control del jugador, sin fundido, cámara de juego cerca del jugador):
    // condición para la colocación automática de ventanas nuevas.
    bool gameplay_ready_ = false;
    uint64_t ready_since_ms_ = 0;  // desde cuándo se cumplen las condiciones sin interrupción
    Vec3 last_ped_pos_;

    bool ready_ = false;
    uint64_t epoch_ = ~0ull;
    int compositor_focus_ = -1;
    int last_active_ = -1;

    bool desktop_ = false;
    float cursor_x_ = 0.5f;
    float cursor_y_ = 0.5f;
    Hit target_;
    int motion_slot_ = -1;
    float last_u_ = -1.0f;
    float last_v_ = -1.0f;
    int drag_slot_ = -1;
    uint32_t buttons_ = 0;
    int button_slot_[5] = {-1, -1, -1, -1, -1};

    // Escritorio plano
    bool flat_ = false;
    int z_order_[gtwl::kMaxSlots] = {};  // de atrás hacia delante
    int z_count_ = 0;
    WmDrag wm_drag_ = WmDrag::None;
    int wm_slot_ = -1;
    uint32_t wm_edges_ = 0;
    float wm_start_mx_ = 0.0f, wm_start_my_ = 0.0f;
    float wm_start_cx_ = 0.0f, wm_start_cy_ = 0.0f;
    DeskRect wm_start_rect_;
    uint32_t wm_start_pw_ = 0, wm_start_ph_ = 0;
    int wm_req_w_ = 0, wm_req_h_ = 0;
    uint64_t wm_last_resize_ms_ = 0;
    int hover_task_ = -1;
    uint32_t work_w_ = 0, work_h_ = 0;

    // Barra de tareas del modo escritorio 3D
    ui::Taskbar ui_bar_;
    std::vector<std::wstring> app_names_;
    std::vector<ui::Icon> app_icons_;
    uint32_t app_gen_ = 0;
    uint32_t icons_gen_ = 0;
    void read_icons();
    uint64_t last_apps_ms_ = 0;
    uint32_t key_before_menu_ = gtwl::kNoSlot;
    int drag3d_slot_ = -1;          // ventana que se está moviendo
    float drag3d_dist_ = 2.5f;      // distancia del punto agarrado a la cámara
    float drag3d_off_u_ = 0.0f;     // punto agarrado respecto al centro (en fracción del panel)
    float drag3d_off_v_ = 0.0f;
    bool drag3d_reanchor_ = false;  // estaba anclada: se vuelve a anclar al soltar
    // Redimensionar en el mundo (bordes con decoraciones del cliente)
    int rs_slot_ = -1;
    uint32_t rs_edges_ = 0;
    uint32_t rs_mask_ = 1u;  // botón que sostiene el redimensionado
    PanelBasis rs_basis_;
    float rs_mpp_ = 0.001f;  // metros por píxel al empezar
    uint32_t rs_pw_ = 0, rs_ph_ = 0;
    float rs_gx_ = 0.0f, rs_gy_ = 0.0f;  // punto agarrado (m) en el plano de la ventana
    int rs_req_w_ = 0, rs_req_h_ = 0;
    uint64_t rs_last_ms_ = 0;
    bool rs_reanchor_ = false;
    // Escritorio GTA
    ui::PanelInfo panel_info_;
    uint32_t panel_gen_ = 0;
    uint32_t show_desktop_mask_ = 0;  // ventanas ocultadas por "mostrar escritorio"
    uint64_t last_clear_ms_ = 0;
    ui::TrayInfo tray_info_;
    uint64_t last_tray_ms_ = 0;
    std::string last_notice_;
    int notices_ = 0;
    bool desktop_key_set_ = false;
    float rs_extra_ = 1.0f;  // escala física extra más allá del máximo de píxeles
};
