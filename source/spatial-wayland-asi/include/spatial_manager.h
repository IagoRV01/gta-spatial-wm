// spatial_manager.h — lógica del hilo de script de ScriptHookV: cámara, colocación de
// ventanas en el mundo, raycasting, modo escritorio y teclas F9–F12.
#pragma once

#include <cstdint>

#include "gta_wayland_ipc.h"
#include "rage_math.h"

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
    };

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
    void enter_desktop();
    void exit_desktop(bool announce);
    void toggle_anchor(uint32_t index);
    void on_slot_closed(uint32_t index);
    int active_slot() const;
    int wheel_steps() const;  // + = rueda hacia abajo
    void publish_snapshot();
    void notify(const char* fmt, ...) __attribute__((format(printf, 2, 3)));

    PanelState panels_[gtwl::kMaxSlots];
    CameraBasis camera_{};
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
};
