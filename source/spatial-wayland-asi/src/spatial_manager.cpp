#include "spatial_manager.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "config.h"
#include "input_bridge.h"
#include "ipc_client.h"
#include "natives_min.h"
#include "scene.h"
#include "shv.h"

using namespace gtwl;

namespace {

// Recorta una cadena UTF-8 para no dejar un carácter multibyte a medias al final.
void trim_utf8(char* s) {
    size_t n = std::strlen(s);
    if (n == 0) return;
    size_t i = n;
    while (i > 0 && (static_cast<unsigned char>(s[i - 1]) & 0xC0) == 0x80) --i;
    if (i == 0) {
        s[0] = '\0';
        return;
    }
    const unsigned char lead = static_cast<unsigned char>(s[i - 1]);
    size_t expected = 1;
    if ((lead & 0xE0) == 0xC0) expected = 2;
    else if ((lead & 0xF0) == 0xE0) expected = 3;
    else if ((lead & 0xF8) == 0xF0) expected = 4;
    if (n - (i - 1) < expected) s[i - 1] = '\0';
}

// Lectura de metadatos protegida por el seqlock del compositor.
bool read_meta(const GtwlSlot* s, uint32_t& w, uint32_t& h, char* title, size_t cap) {
    for (int attempt = 0; attempt < 8; ++attempt) {
        const uint32_t s1 = load_acquire(&s->meta_seq);
        if (s1 & 1u) continue;
        const uint32_t tw = load_relaxed(&s->width);
        const uint32_t th = load_relaxed(&s->height);
        char tmp[96];
        std::memcpy(tmp, s->title, sizeof(tmp) - 1);
        tmp[sizeof(tmp) - 1] = '\0';
        fence_acquire();
        if (load_relaxed(&s->meta_seq) == s1) {
            w = tw;
            h = th;
            std::snprintf(title, cap, "%s", tmp);
            trim_utf8(title);
            return true;
        }
    }
    return false;
}

float panel_height(const PanelState& p) {
    if (p.pixel_width == 0 || p.pixel_height == 0) return p.width_m * 9.0f / 16.0f;
    return p.width_m * float(p.pixel_height) / float(p.pixel_width);
}

}  // namespace

SpatialManager& SpatialManager::instance() {
    static SpatialManager manager;
    return manager;
}

void SpatialManager::run() {
    log_line("Hilo de script iniciado");
    input_bridge::install_keyboard_capture();
    for (;;) {
        tick();
        shv_scriptWait(0);
    }
}

void SpatialManager::notify(const char* fmt, ...) {
    char buf[100];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    trim_utf8(buf);
    log_line("Aviso: %s", buf);
    if (!config().notifications) return;
    nat::begin_text_command_thefeed_post("STRING");
    nat::add_text_component_substring_player_name(buf);
    nat::end_text_command_thefeed_post_ticker(false, false);
}

void SpatialManager::read_camera() {
    // Cámara de juego (incluida la primera persona); si hay una cámara de script activa
    // (cinemáticas, móvil, etc.) se usa la cámara renderizada final.
    const bool gameplay = nat::is_gameplay_cam_rendering();
    const Vec3 pos = v3(gameplay ? nat::get_gameplay_cam_coord() : nat::get_final_rendered_cam_coord());
    const Vec3 rot = v3(gameplay ? nat::get_gameplay_cam_rot(2) : nat::get_final_rendered_cam_rot(2));
    const float fov = gameplay ? nat::get_gameplay_cam_fov() : nat::get_final_rendered_cam_fov();
    camera_ = camera_from_rotation(pos, rot, fov);
}

void SpatialManager::read_player() {
    ped_ = nat::player_ped_id();
    in_vehicle_ = ped_ != 0 && nat::is_ped_in_any_vehicle(ped_, false);
    vehicle_ = in_vehicle_ ? nat::get_vehicle_ped_is_in(ped_, false) : 0;
    // Justo al cargar, la cámara es la de transición (a decenas de metros del jugador):
    // colocar ahí una ventana la dejaría lejos o detrás de la cámara de juego.
    // Además, tras cargar, el juego teletransporta al jugador a su punto de guardado unos
    // segundos después: se exige que todo se mantenga estable 6 s y un salto de >20 m entre
    // ticks (teletransporte, muerte, cambio de personaje) reinicia la cuenta.
    bool ok = false;
    if (ped_ != 0 && nat::does_entity_exist(ped_)) {
        const Vec3 ped_pos = v3(nat::get_entity_coords(ped_, true));
        const bool teleported = length(ped_pos - last_ped_pos_) > 20.0f;
        last_ped_pos_ = ped_pos;
        ok = !teleported && nat::is_player_control_on(nat::player_id()) && nat::is_screen_faded_in() &&
             nat::is_gameplay_cam_rendering() && length(ped_pos - camera_.pos) < 15.0f;
    }
    const uint64_t now = GetTickCount64();
    if (!ok) ready_since_ms_ = 0;
    else if (ready_since_ms_ == 0) ready_since_ms_ = now;
    gameplay_ready_ = ok && now - ready_since_ms_ >= 6000;
}

bool SpatialManager::entity_frame(int entity, EntityFrame& f) const {
    if (entity == 0 || !nat::does_entity_exist(entity)) return false;
    f.pos = v3(nat::get_entity_coords(entity, true));
    const Vec3 ox = v3(nat::get_offset_from_entity_in_world_coords(entity, 1.0f, 0.0f, 0.0f));
    const Vec3 oy = v3(nat::get_offset_from_entity_in_world_coords(entity, 0.0f, 1.0f, 0.0f));
    const Vec3 oz = v3(nat::get_offset_from_entity_in_world_coords(entity, 0.0f, 0.0f, 1.0f));
    f.right = normalize(ox - f.pos, v3(1, 0, 0));
    f.forward = normalize(oy - f.pos, v3(0, 1, 0));
    f.up = normalize(oz - f.pos, v3(0, 0, 1));
    return true;
}

// ---------------------------------------------------------------------------------------
// Sincronización con los slots del compositor
// ---------------------------------------------------------------------------------------

void SpatialManager::restore_placement(uint32_t index, const SlotSample& s) {
    PanelState& p = panels_[index];
    if (s.placement_generation != p.generation) return;
    if (!(s.placement_flags & kPlacementPlaced) || (s.placement_flags & kPlacementAnchored)) {
        // Las entidades no sobreviven a un reinicio del juego: una ventana que estaba
        // anclada se vuelve a colocar frente al jugador.
        return;
    }
    p.pos = v3(s.pos[0], s.pos[1], s.pos[2]);
    p.yaw_deg = s.yaw_deg;
    p.pitch_deg = s.pitch_deg;
    p.width_m = std::clamp(s.width_m, 0.25f, 25.0f);
    p.placed = true;
    log_line("Slot %u: colocación restaurada (%.1f, %.1f, %.1f)", index, p.pos.x, p.pos.y, p.pos.z);
}

void SpatialManager::save_placement(uint32_t index) {
    IpcClient& ipc = IpcClient::instance();
    IpcClient::Reader reader(ipc);
    uint8_t* base = reader.base();
    if (!base) return;
    const PanelState& p = panels_[index];
    GtwlSlot* s = slot(base, index);
    if (load_acquire(&s->generation) != p.generation) return;

    const Vec3 world = p.anchored && p.basis_valid ? p.basis.center : p.pos;
    s->placement_flags = (p.placed ? kPlacementPlaced : 0u) | (p.anchored ? kPlacementAnchored : 0u);
    s->pos[0] = world.x;
    s->pos[1] = world.y;
    s->pos[2] = world.z;
    s->yaw_deg = p.yaw_deg;
    s->pitch_deg = p.anchored ? p.local_pitch_deg : p.pitch_deg;
    s->width_m = p.width_m;
    s->local_offset[0] = p.local_offset.x;
    s->local_offset[1] = p.local_offset.y;
    s->local_offset[2] = p.local_offset.z;
    s->local_yaw_deg = p.local_yaw_deg;
    s->anchor_entity = static_cast<uint32_t>(p.anchor_entity);
    fence_release();
    store_release(&s->placement_generation, p.generation);
}

void SpatialManager::sample_slots(uint8_t* base, SlotSample* out) {
    const uint32_t focus = load_acquire(&header(base)->focused_slot);
    compositor_focus_ = focus < kMaxSlots ? static_cast<int>(focus) : -1;
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        const GtwlSlot* s = slot(base, i);
        SlotSample& o = out[i];
        o.state = load_acquire(&s->state);
        o.generation = load_acquire(&s->generation);
        o.meta_ok = read_meta(s, o.width, o.height, o.title, sizeof(o.title));
        o.placement_generation = load_acquire(&s->placement_generation);
        o.placement_flags = s->placement_flags;
        std::memcpy(o.pos, s->pos, sizeof(o.pos));
        o.yaw_deg = s->yaw_deg;
        o.pitch_deg = s->pitch_deg;
        o.width_m = s->width_m;
    }
}

void SpatialManager::apply_samples(const SlotSample* samples) {
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        const SlotSample& s = samples[i];
        PanelState& p = panels_[i];

        if (s.state == kSlotFree) {
            if (p.active) on_slot_closed(i);
            p = PanelState{};
            continue;
        }
        if (!p.active || p.generation != s.generation) {
            if (p.active) on_slot_closed(i);
            p = PanelState{};
            p.active = true;
            p.generation = s.generation;
            p.width_m = config().default_width_m;
            restore_placement(i, s);
            last_active_ = static_cast<int>(i);
        }
        p.mapped = s.state == kSlotMapped;
        if (s.meta_ok) {
            std::memcpy(p.title, s.title, sizeof(p.title));
            if (s.width > 0 && s.height > 0) {
                p.pixel_width = s.width;
                p.pixel_height = s.height;
            }
        }
    }

    // Ventanas nuevas sin colocación: aparecen frente al jugador.
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        PanelState& p = panels_[i];
        if (gameplay_ready_ && p.active && p.mapped && !p.placed && p.pixel_width > 0) {
            place_in_front(i);
            notify("Ventana: %s", p.title[0] ? p.title : "(sin título)");
        }
    }
}

void SpatialManager::on_slot_closed(uint32_t index) {
    const int i = static_cast<int>(index);
    if (target_.slot == i) target_ = Hit{};
    if (motion_slot_ == i) motion_slot_ = -1;
    if (drag_slot_ == i) drag_slot_ = -1;
    for (int& b : button_slot_) {
        if (b == i) b = -1;
    }
    if (last_active_ == i) last_active_ = -1;
    if (input_bridge::key_target() == index) input_bridge::set_key_target(kNoSlot);
    if (desktop_) {
        bool any = false;
        for (uint32_t j = 0; j < kMaxSlots; ++j) {
            if (j != index && panels_[j].active && panels_[j].placed) any = true;
        }
        if (!any) exit_desktop(true);
    }
}

int SpatialManager::active_slot() const {
    auto usable = [&](int i) { return i >= 0 && i < int(kMaxSlots) && panels_[i].active && panels_[i].mapped; };
    if (desktop_ && usable(static_cast<int>(input_bridge::key_target()))) {
        return static_cast<int>(input_bridge::key_target());
    }
    if (usable(compositor_focus_)) return compositor_focus_;
    if (usable(last_active_)) return last_active_;
    for (int i = 0; i < int(kMaxSlots); ++i) {
        if (usable(i)) return i;
    }
    return -1;
}

// ---------------------------------------------------------------------------------------
// Colocación y transformaciones
// ---------------------------------------------------------------------------------------

void SpatialManager::compute_basis(uint32_t index) {
    PanelState& p = panels_[index];
    if (!p.active || !p.placed) {
        p.basis_valid = false;
        return;
    }
    const float h = panel_height(p);
    if (p.anchored) {
        EntityFrame f;
        if (!entity_frame(p.anchor_entity, f)) {
            // El vehículo desapareció: la ventana se queda fija donde estaba.
            if (p.basis_valid) {
                p.pos = p.basis.center;
                yaw_pitch_from_direction(p.basis.normal, p.yaw_deg, p.pitch_deg);
            }
            p.anchored = false;
            p.anchor_entity = 0;
            save_placement(index);
            notify("Entidad perdida: ventana fijada en el mundo");
        } else {
            const Vec3 center = f.pos + f.right * p.local_offset.x + f.forward * p.local_offset.y + f.up * p.local_offset.z;
            const Vec3 lf = direction_from_yaw_pitch(p.local_yaw_deg, p.local_pitch_deg);
            const Vec3 facing = f.right * lf.x + f.forward * lf.y + f.up * lf.z;
            p.basis = make_panel_basis(center, facing, f.up, p.width_m, h);
            p.basis_valid = true;
            return;
        }
    }
    p.basis = make_panel_basis(p.pos, direction_from_yaw_pitch(p.yaw_deg, p.pitch_deg), v3(0, 0, 1), p.width_m, h);
    p.basis_valid = true;
}

void SpatialManager::update_transforms() {
    for (uint32_t i = 0; i < kMaxSlots; ++i) compute_basis(i);
}

void SpatialManager::place_in_front(uint32_t index) {
    const Config& cfg = config();
    PanelState& p = panels_[index];
    if (p.width_m <= 0.0f) p.width_m = cfg.default_width_m;

    Vec3 origin = camera_.pos;
    if (ped_ != 0 && nat::does_entity_exist(ped_)) {
        origin = v3(nat::get_entity_coords(ped_, true)) + v3(0.0f, 0.0f, cfg.spawn_height_m);
    }
    const Vec3 forward = normalize(v3(camera_.forward.x, camera_.forward.y, 0.0f), camera_.forward);
    const Vec3 right = normalize(cross(forward, v3(0, 0, 1)), camera_.right);
    const float step = p.width_m + 0.1f;

    // Huecos candidatos: centro, derecha, izquierda, 2×derecha… sin solapar otras ventanas.
    Vec3 center = origin + forward * cfg.spawn_distance_m;
    static const int kOffsets[] = {0, 1, -1, 2, -2, 3, -3, 4};
    for (int off : kOffsets) {
        const Vec3 candidate = origin + forward * cfg.spawn_distance_m + right * (float(off) * step);
        bool overlap = false;
        for (uint32_t j = 0; j < kMaxSlots; ++j) {
            const PanelState& o = panels_[j];
            if (j == index || !o.active || !o.placed || !o.basis_valid) continue;
            const float min_dist = (p.width_m + o.basis.width_m) * 0.5f;
            if (length(o.basis.center - candidate) < min_dist) {
                overlap = true;
                break;
            }
        }
        center = candidate;
        if (!overlap) break;
    }

    float yaw = 0.0f, pitch = 0.0f;
    yaw_pitch_from_direction(camera_.pos - center, yaw, pitch);
    p.pos = center;
    p.yaw_deg = yaw;
    p.pitch_deg = std::clamp(pitch, -60.0f, 60.0f);
    p.placed = true;
    p.anchored = false;
    p.anchor_entity = 0;
    compute_basis(index);
    save_placement(index);
    log_line("Slot %u colocado en (%.2f, %.2f, %.2f) yaw=%.1f pitch=%.1f | cámara (%.2f, %.2f, %.2f) fwd (%.2f, %.2f, %.2f)",
             index, center.x, center.y, center.z, p.yaw_deg, p.pitch_deg, camera_.pos.x, camera_.pos.y,
             camera_.pos.z, camera_.forward.x, camera_.forward.y, camera_.forward.z);
}

void SpatialManager::toggle_anchor(uint32_t index) {
    PanelState& p = panels_[index];
    if (!p.active || !p.placed || !p.basis_valid) return;

    if (p.anchored) {
        p.pos = p.basis.center;
        yaw_pitch_from_direction(p.basis.normal, p.yaw_deg, p.pitch_deg);
        p.anchored = false;
        p.anchor_entity = 0;
        save_placement(index);
        notify("Ventana desanclada");
        return;
    }

    const int entity = in_vehicle_ ? vehicle_ : ped_;
    EntityFrame f;
    if (!entity_frame(entity, f)) return;
    const Vec3 d = p.basis.center - f.pos;
    p.local_offset = v3(dot(d, f.right), dot(d, f.forward), dot(d, f.up));
    const Vec3 n = p.basis.normal;
    yaw_pitch_from_direction(v3(dot(n, f.right), dot(n, f.forward), dot(n, f.up)), p.local_yaw_deg, p.local_pitch_deg);
    p.anchored = true;
    p.anchor_entity = entity;
    save_placement(index);
    notify(in_vehicle_ ? "Ventana anclada al vehículo" : "Ventana anclada al jugador");
}

// ---------------------------------------------------------------------------------------
// Raycasting e interacción
// ---------------------------------------------------------------------------------------

SpatialManager::Hit SpatialManager::raycast(Vec3 origin, Vec3 dir, int only_slot, bool clamp) const {
    Hit best;
    float best_t = config().max_ray_distance_m;
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        if (only_slot >= 0 && int(i) != only_slot) continue;
        const PanelState& p = panels_[i];
        if (!p.active || !p.mapped || !p.placed || !p.basis_valid) continue;
        float t = 0, u = 0, v = 0;
        if (ray_panel(origin, dir, p.basis, clamp, t, u, v) && (t < best_t || only_slot >= 0)) {
            best_t = t;
            best.slot = int(i);
            best.t = t;
            best.u = u;
            best.v = v;
        }
    }
    return best;
}

int SpatialManager::wheel_steps() const {
    // Rueda arriba = arma anterior / scroll up; rueda abajo = arma siguiente / scroll down.
    const bool up = nat::is_disabled_control_just_pressed(nat::kPadPlayer, nat::INPUT_CURSOR_SCROLL_UP) ||
                    nat::is_disabled_control_just_pressed(nat::kPadPlayer, nat::INPUT_WEAPON_WHEEL_PREV);
    const bool down = nat::is_disabled_control_just_pressed(nat::kPadPlayer, nat::INPUT_CURSOR_SCROLL_DOWN) ||
                      nat::is_disabled_control_just_pressed(nat::kPadPlayer, nat::INPUT_WEAPON_WHEEL_NEXT);
    return (down ? 1 : 0) - (up ? 1 : 0);
}

void SpatialManager::enter_desktop() {
    if (target_.slot < 0) {
        notify("Mira una ventana para entrar en modo escritorio");
        return;
    }
    desktop_ = true;
    cursor_x_ = 0.5f;  // el rayo central ya apunta a la ventana
    cursor_y_ = 0.5f;
    buttons_ = input_bridge::poll_mouse_buttons();  // ignora botones ya pulsados
    for (int& b : button_slot_) b = -1;
    drag_slot_ = -1;
    motion_slot_ = -1;
    const uint32_t s = static_cast<uint32_t>(target_.slot);
    input_bridge::set_key_target(s);
    IpcClient::instance().push(kEvFocus, s, 0, 0, 0, 0, 0);
    last_active_ = target_.slot;
    notify("Modo escritorio: %s (%s vuelve al juego)", panels_[s].title[0] ? panels_[s].title : "ventana",
           config().key_desktop_name);
}

void SpatialManager::exit_desktop(bool announce) {
    IpcClient& ipc = IpcClient::instance();
    for (int b = 0; b < input_bridge::kMouseButtonCount; ++b) {
        if (button_slot_[b] >= 0) {
            ipc.push(kEvPointerButton, uint32_t(button_slot_[b]), 0, 0, input_bridge::mouse_button_code(b), 0, 0);
            button_slot_[b] = -1;
        }
    }
    if (motion_slot_ >= 0) ipc.push(kEvPointerLeave, uint32_t(motion_slot_), 0, 0, 0, 0, 0);
    motion_slot_ = -1;
    drag_slot_ = -1;
    input_bridge::set_key_target(kNoSlot);
    ipc.push(kEvFocus, kNoSlot, 0, 0, 0, 0, 0);
    desktop_ = false;
    if (announce) notify("Modo juego");
}

void SpatialManager::handle_desktop() {
    IpcClient& ipc = IpcClient::instance();
    // Bloquea al personaje, la cámara y el menú de pausa: el teclado y el ratón son de la ventana.
    nat::disable_all_control_actions(nat::kPadPlayer);
    nat::disable_all_control_actions(nat::kPadCamera);
    nat::disable_all_control_actions(nat::kPadFrontend);
    // Sin entrada el personaje "se aburre" y GTA activa su cámara cinemática de inactividad,
    // que desplazaría las ventanas bajo el cursor.
    nat::invalidate_idle_cam();
    nat::invalidate_cinematic_vehicle_idle_mode();

    const float aspect = g_screen_aspect.load(std::memory_order_relaxed);
    const float sens = config().mouse_sensitivity;
    const float dx = nat::get_disabled_control_normal(nat::kPadPlayer, nat::INPUT_LOOK_LR);
    const float dy = nat::get_disabled_control_normal(nat::kPadPlayer, nat::INPUT_LOOK_UD);
    cursor_x_ = std::clamp(cursor_x_ + dx * sens, 0.0f, 1.0f);
    cursor_y_ = std::clamp(cursor_y_ + dy * sens * aspect, 0.0f, 1.0f);

    const Vec3 dir = screen_ray(camera_, cursor_x_, cursor_y_, aspect);
    // Mientras se arrastra, el rayo se proyecta sobre el plano de la ventana pulsada
    // (recortado a sus bordes) para que la selección de texto no se corte.
    target_ = drag_slot_ >= 0 ? raycast(camera_.pos, dir, drag_slot_, true) : raycast(camera_.pos, dir, -1, false);

    if (target_.slot >= 0) {
        if (target_.slot != motion_slot_ || std::fabs(target_.u - last_u_) > 1e-5f ||
            std::fabs(target_.v - last_v_) > 1e-5f) {
            ipc.push(kEvPointerMotion, uint32_t(target_.slot), target_.u, target_.v, 0, 0, 0);
            motion_slot_ = target_.slot;
            last_u_ = target_.u;
            last_v_ = target_.v;
        }
    } else if (motion_slot_ >= 0) {
        ipc.push(kEvPointerLeave, uint32_t(motion_slot_), 0, 0, 0, 0, 0);
        motion_slot_ = -1;
    }

    const uint32_t mask = input_bridge::poll_mouse_buttons();
    const uint32_t changed = mask ^ buttons_;
    for (int b = 0; b < input_bridge::kMouseButtonCount; ++b) {
        if (!(changed & (1u << b))) continue;
        const uint32_t code = input_bridge::mouse_button_code(b);
        if (mask & (1u << b)) {
            if (target_.slot >= 0) {
                const uint32_t s = uint32_t(target_.slot);
                ipc.push(kEvPointerButton, s, 0, 0, code, 1, 0);
                button_slot_[b] = target_.slot;
                if (drag_slot_ < 0) drag_slot_ = target_.slot;
                if (input_bridge::key_target() != s) input_bridge::set_key_target(s);
                last_active_ = target_.slot;
            }
        } else if (button_slot_[b] >= 0) {
            ipc.push(kEvPointerButton, uint32_t(button_slot_[b]), 0, 0, code, 0, 0);
            button_slot_[b] = -1;
        }
    }
    buttons_ = mask;
    bool any_held = false;
    for (int b : button_slot_) any_held = any_held || b >= 0;
    if (!any_held) drag_slot_ = -1;

    if (!input_bridge::f11_held() && target_.slot >= 0) {
        const int steps = wheel_steps();
        if (steps != 0) ipc.push(kEvPointerAxis, uint32_t(target_.slot), 0, 0, 0, 0, float(steps));
    }
}

void SpatialManager::handle_scaling() {
    if (!input_bridge::f11_held()) return;
    static const int kWheelControls[] = {nat::INPUT_WEAPON_WHEEL_NEXT,  nat::INPUT_WEAPON_WHEEL_PREV,
                                         nat::INPUT_SELECT_NEXT_WEAPON, nat::INPUT_SELECT_PREV_WEAPON,
                                         nat::INPUT_CURSOR_SCROLL_UP,   nat::INPUT_CURSOR_SCROLL_DOWN,
                                         nat::INPUT_PREV_WEAPON,        nat::INPUT_NEXT_WEAPON};
    for (int control : kWheelControls) nat::disable_control_action(nat::kPadPlayer, control, true);

    const int steps = -wheel_steps();  // rueda arriba = más grande
    if (steps == 0 || target_.slot < 0) return;
    const uint32_t index = uint32_t(target_.slot);
    PanelState& p = panels_[index];
    const float factor = std::pow(1.1f, float(steps));

    if (input_bridge::shift_held()) {
        // Shift+F11+rueda: cambia la resolución en píxeles de la ventana (xdg configure).
        if (p.pixel_width == 0 || p.pixel_height == 0) return;
        const float aspect = float(p.pixel_height) / float(p.pixel_width);
        const int w = std::clamp(int(std::lround(float(p.pixel_width) * factor)), 320, int(kMaxWidth));
        const int h = std::clamp(int(std::lround(float(w) * aspect)), 200, int(kMaxHeight));
        IpcClient::instance().push(kEvResize, index, 0, 0, uint32_t(w), h, 0);
        notify("Resolución: %dx%d", w, h);
    } else {
        p.width_m = std::clamp(p.width_m * factor, 0.25f, 25.0f);
        compute_basis(index);
        save_placement(index);
    }
}

void SpatialManager::handle_hotkeys(uint32_t hotkeys) {
    using namespace input_bridge;
    IpcClient& ipc = IpcClient::instance();

    if (hotkeys & kHotkeyF9) {
        if (desktop_) exit_desktop(true);
        else enter_desktop();
    }
    if (hotkeys & kHotkeyF10) {
        const int s = active_slot();
        if (s < 0) {
            ipc.push(kEvSpawn, kNoSlot, 0, 0, kSpawnTerminal, 0, 0);
            notify("Abriendo terminal…");
        } else {
            place_in_front(uint32_t(s));
            notify("Ventana invocada: %s", panels_[s].title[0] ? panels_[s].title : "(sin título)");
        }
    }
    if (hotkeys & kHotkeyF10Shift) {
        ipc.push(kEvSpawn, kNoSlot, 0, 0, kSpawnTerminal, 0, 0);
        notify("Abriendo terminal nueva…");
    }
    if (hotkeys & kHotkeyClose) {
        const int s = target_.slot >= 0 ? target_.slot : active_slot();
        if (s >= 0) {
            ipc.push(kEvClose, uint32_t(s), 0, 0, 0, 0, 0);
            notify("Cerrando: %s", panels_[s].title[0] ? panels_[s].title : "ventana");
        }
    }
    if (hotkeys & kHotkeyF12) {
        const int s = target_.slot >= 0 ? target_.slot : active_slot();
        if (s >= 0) toggle_anchor(uint32_t(s));
        else notify("No hay ninguna ventana que anclar");
    }
}

void SpatialManager::publish_snapshot() {
    SceneSnapshot snap;
    snap.desktop_mode = desktop_;
    snap.camera = camera_;
    const uint32_t key_slot = input_bridge::key_target();
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        const PanelState& p = panels_[i];
        if (!ready_ || !p.active || !p.mapped || !p.placed || !p.basis_valid) continue;
        PanelView& v = snap.panels[snap.panel_count++];
        v.slot = i;
        v.generation = p.generation;
        v.basis = p.basis;
        v.targeted = target_.slot == int(i);
        v.focused = desktop_ && key_slot == i;
        v.cursor_visible = target_.slot == int(i);
        v.cursor_u = target_.u;
        v.cursor_v = target_.v;
    }
    snap.screen_cursor_visible = ready_ && desktop_ && target_.slot < 0;
    snap.screen_cursor_x = cursor_x_;
    snap.screen_cursor_y = cursor_y_;
    SceneBuffer::instance().publish(snap);
}

void SpatialManager::tick() {
    const uint64_t now = GetTickCount64();
    IpcClient& ipc = IpcClient::instance();
    const bool ready = ipc.maintain(now);
    input_bridge::flush_pending(now);
    const uint32_t hotkeys = input_bridge::take_hotkeys();

    if (ready != ready_) {
        ready_ = ready;
        if (ready) {
            notify("Compositor Wayland conectado");
        } else {
            if (desktop_) exit_desktop(false);
            notify("Compositor Wayland desconectado");
        }
    }

    read_camera();
    if (!ready) {
        target_ = Hit{};
        if (hotkeys) notify("gta-wayland-compositor no está en marcha");
        publish_snapshot();
        return;
    }

    if (ipc.epoch() != epoch_) {
        // Nueva sesión del compositor o GTA recién conectado: se releen todos los slots
        // y se restauran las colocaciones guardadas en la memoria compartida.
        epoch_ = ipc.epoch();
        for (auto& p : panels_) p = PanelState{};
        target_ = Hit{};
        motion_slot_ = drag_slot_ = -1;
        if (desktop_) exit_desktop(false);
    }

    ipc.heartbeat(now);
    read_player();
    SlotSample samples[kMaxSlots];
    bool sampled = false;
    {
        IpcClient::Reader reader(ipc);
        if (uint8_t* base = reader.base()) {
            sample_slots(base, samples);
            sampled = true;
        }
    }
    if (sampled) apply_samples(samples);  // sin bloqueo: puede enviar eventos y guardar colocación
    update_transforms();

    if (!desktop_) target_ = raycast(camera_.pos, camera_.forward, -1, false);
    handle_hotkeys(hotkeys);
    handle_scaling();
    if (desktop_) handle_desktop();

    publish_snapshot();
}
