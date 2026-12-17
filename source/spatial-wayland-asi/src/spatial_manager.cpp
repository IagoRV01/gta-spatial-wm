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

constexpr float kTaskbarHeight = 48.0f;
constexpr float kTaskItemHeight = 40.0f;
constexpr float kTaskItemWidth = 172.0f;
constexpr float kTaskLauncherWidth = 44.0f;
constexpr float kTaskGap = 6.0f;

float screen_w() { return float(std::max<uint32_t>(g_screen_width.load(std::memory_order_relaxed), 640)); }
float screen_h() { return float(std::max<uint32_t>(g_screen_height.load(std::memory_order_relaxed), 480)); }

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
    last_notice_ = buf;
    ++notices_;
    if (desktop_ || session_active()) {
        // En modo escritorio (y en el escritorio GTA) el feed de GTA está oculto: el aviso sale
        // en la barra de tareas.
        if (!flat_) ui_bar_.toast(buf, GetTickCount64());
        return;
    }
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
    const float n = nat::get_final_rendered_cam_near_clip();
    const float f = nat::get_final_rendered_cam_far_clip();
    if (n > 0.001f && n < 10.0f) near_clip_ = n;
    if (f > n + 1.0f && f < 1.0e7f) far_clip_ = f;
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
    p.width_m = std::clamp(s.width_m, 0.15f, 60.0f);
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
        o.flags = load_relaxed(&s->flags);
        o.move_serial = load_acquire(&s->move_serial);
        o.resize_serial = load_acquire(&s->resize_serial);
        o.resize_edges = load_relaxed(&s->resize_edges);
        o.minimize_serial = load_acquire(&s->minimize_serial);
        o.app_index = load_acquire(&s->app_index);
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
            p.move_serial = s.move_serial;
            p.resize_serial = s.resize_serial;
            p.minimize_serial = s.minimize_serial;
            p.pending_focus = desktop_;
            restore_placement(i, s);
            last_active_ = static_cast<int>(i);
        }
        p.mapped = s.state == kSlotMapped;
        const bool was_max = p.maximized;
        p.maximized = (s.flags & kSlotFlagMaximized) != 0;
        if (was_max != p.maximized && p.placed) p.rescale_pending = true;
        p.app_index = s.app_index < kMaxApps ? int(s.app_index) : -1;
        if (s.move_serial != p.move_serial) {
            p.move_serial = s.move_serial;
            p.want_move = true;
        }
        if (s.resize_serial != p.resize_serial) {
            p.resize_serial = s.resize_serial;
            p.want_resize_edges = s.resize_edges;
        }
        if (s.minimize_serial != p.minimize_serial) {
            p.minimize_serial = s.minimize_serial;
            p.want_minimize = true;
        }
        if (s.meta_ok) {
            std::memcpy(p.title, s.title, sizeof(p.title));
            if (s.width > 0 && s.height > 0) {
                // Al maximizar/restaurar el tamaño físico sigue a los píxeles (más grande, no
                // solo más resolución), como en un escritorio.
                if (p.rescale_pending && p.pixel_width > 0 && s.width != p.pixel_width) {
                    p.width_m = std::clamp(p.width_m * float(s.width) / float(p.pixel_width), 0.15f, 60.0f);
                    p.rescale_pending = false;
                }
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
    if (wm_slot_ == i) {
        wm_drag_ = WmDrag::None;
        wm_slot_ = -1;
    }
    if (drag3d_slot_ == i) drag3d_slot_ = -1;
    if (rs_slot_ == i) rs_slot_ = -1;
    if (desktop_ && flat_) {
        // El escritorio plano sigue abierto aunque no queden ventanas.
        if (input_bridge::key_target() == index) desk_focus(top_visible(i));
        return;
    }
    if (desktop_ && !flat_) {
        // GTA es el escritorio: sigue abierto aunque no queden ventanas.
        if (input_bridge::key_target() == index) focus_3d(-1);
        if (key_before_menu_ == index) key_before_menu_ = kNoSlot;
        return;
    }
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
    p.minimized = false;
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
        if (!p.active || !p.mapped || !p.placed || !p.basis_valid || p.minimized) continue;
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
    if (config().desktop_flat) {
        if (!ready_) {
            notify("gta-wayland-compositor no está en marcha");
            return;
        }
        const int s = target_.slot >= 0 ? target_.slot : active_slot();
        desktop_ = true;
        flat_ = true;
        cursor_x_ = 0.5f;
        cursor_y_ = 0.5f;
        int ignored_x = 0, ignored_y = 0;
        input_bridge::take_raw_mouse(ignored_x, ignored_y);  // movimiento acumulado en modo juego
        input_bridge::take_raw_presses();
        buttons_ = input_bridge::poll_mouse_buttons();
        for (int& b : button_slot_) b = -1;
        drag_slot_ = -1;
        motion_slot_ = -1;
        wm_drag_ = WmDrag::None;
        wm_slot_ = -1;
        hover_task_ = -1;
        sync_z_order();
        for (uint32_t i = 0; i < kMaxSlots; ++i) {
            PanelState& p = panels_[i];
            p.pending_focus = false;
            if (p.active && p.mapped && !p.desk_placed && p.pixel_width > 0) desk_place_new(i);
        }
        if (s >= 0) {
            panels_[s].minimized = false;
            raise(s);
        }
        desk_focus(s >= 0 ? s : top_visible());
        publish_work_area();
        log_line("Escritorio plano: %d ventana(s), foco en %d (%s vuelve al juego)", z_count_, s,
                 config().key_desktop_name);
        return;
    }
    if (!ready_) {
        notify("gta-wayland-compositor no está en marcha");
        return;
    }
    desktop_ = true;
    cursor_x_ = 0.5f;  // el rayo central apunta a la ventana mirada (si la hay)
    cursor_y_ = 0.5f;
    {
        int ignored_x = 0, ignored_y = 0;
        input_bridge::take_raw_mouse(ignored_x, ignored_y);
        input_bridge::take_raw_presses();
    }
    buttons_ = input_bridge::poll_mouse_buttons();  // ignora botones ya pulsados
    for (int& b : button_slot_) b = -1;
    drag_slot_ = -1;
    motion_slot_ = -1;
    ui_bar_.menu_open = false;
    ui_bar_.hover = ui::Hit{};
    // Teclado a la ventana mirada; si no se mira ninguna, se captura sin destino.
    focus_3d(target_.slot);
    notify("Modo escritorio (%s vuelve al juego)", config().key_desktop_name);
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
    close_menu();
    if (drag3d_slot_ >= 0) {
        save_placement(uint32_t(drag3d_slot_));
        drag3d_slot_ = -1;
    }
    if (rs_slot_ >= 0) {
        save_placement(uint32_t(rs_slot_));
        rs_slot_ = -1;
    }
    input_bridge::set_key_target(kNoSlot);
    ipc.push(kEvFocus, kNoSlot, 0, 0, 0, 0, 0);
    desktop_ = false;
    flat_ = false;
    wm_drag_ = WmDrag::None;
    wm_slot_ = -1;
    hover_task_ = -1;
    if (announce) notify("Modo juego");
}

void SpatialManager::move_cursor(float aspect) {
    int rx = 0, ry = 0;
    if (input_bridge::take_raw_mouse(rx, ry)) {
        // Raw input: 1 cuenta del ratón = 1 píxel, como el cursor del escritorio.
        cursor_x_ = std::clamp(cursor_x_ + float(rx) / screen_w(), 0.0f, 1.0f);
        cursor_y_ = std::clamp(cursor_y_ + float(ry) / screen_h(), 0.0f, 1.0f);
        return;
    }
    // Sin WM_INPUT: controles de GTA (limitados a ±1 por frame).
    const float sens = config().mouse_sensitivity;
    cursor_x_ = std::clamp(cursor_x_ + nat::get_disabled_control_normal(nat::kPadPlayer, nat::INPUT_LOOK_LR) * sens, 0.0f, 1.0f);
    cursor_y_ = std::clamp(cursor_y_ + nat::get_disabled_control_normal(nat::kPadPlayer, nat::INPUT_LOOK_UD) * sens * aspect,
                           0.0f, 1.0f);
}

void SpatialManager::handle_desktop() {
    IpcClient& ipc = IpcClient::instance();
    // Bloquea al personaje, la cámara y el menú de pausa: el teclado y el ratón son de las ventanas.
    nat::disable_all_control_actions(nat::kPadPlayer);
    nat::disable_all_control_actions(nat::kPadCamera);
    nat::disable_all_control_actions(nat::kPadFrontend);
    // Sin entrada el personaje "se aburre" y GTA activa su cámara cinemática de inactividad,
    // que desplazaría las ventanas bajo el cursor.
    nat::invalidate_idle_cam();
    nat::invalidate_cinematic_vehicle_idle_mode();
    if (config().hide_hud) {
        nat::hide_hud_and_radar_this_frame();
        nat::thefeed_hide_this_frame();
        nat::hide_help_text_this_frame();
    }

    const float aspect = g_screen_aspect.load(std::memory_order_relaxed);
    move_cursor(aspect);
    const int mx = int(cursor_x_ * (screen_w() - 1.0f));
    const int my = int(cursor_y_ * (screen_h() - 1.0f));

    // Ventanas nuevas abiertas desde el escritorio: reciben el teclado.
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        PanelState& p = panels_[i];
        if (p.pending_focus && p.active && p.mapped && p.placed) {
            p.pending_focus = false;
            p.minimized = false;
            if (!ui_bar_.menu_open) focus_3d(int(i));
            else key_before_menu_ = i;
        }
    }
    if (ui_bar_.menu_open) handle_menu_keys();

    // ¿Barra de tareas / menú bajo el cursor? (salvo arrastre en curso sobre una ventana)
    const ui::Hit ui_hit = drag_slot_ >= 0 ? ui::Hit{} : ui_bar_.hit(mx, my);
    ui_bar_.hover = ui_hit;
    if (ui_hit.kind != ui::HitKind::None) {
        target_ = Hit{};
    } else {
        const Vec3 dir = screen_ray(camera_, cursor_x_, cursor_y_, aspect);
        // Mientras se arrastra, el rayo se proyecta sobre el plano de la ventana pulsada
        // (recortado a sus bordes) para que la selección de texto no se corte.
        target_ = drag_slot_ >= 0 ? raycast(camera_.pos, dir, drag_slot_, true) : raycast(camera_.pos, dir, -1, false);
    }

    // Mover ventanas: barra de título (petición xdg_toplevel.move del cliente) o Alt+arrastrar.
    {
        const uint32_t held = input_bridge::poll_mouse_buttons();
        for (uint32_t i = 0; i < kMaxSlots; ++i) {
            PanelState& p = panels_[i];
            if (!p.want_move && p.want_resize_edges == 0) continue;
            const bool held_here = (held & 1u) && button_slot_[0] == int(i);
            if (drag3d_slot_ < 0 && rs_slot_ < 0 && held_here) {
                if (p.want_resize_edges != 0) start_resize3d(int(i), p.want_resize_edges, aspect);
                else if (p.want_move) start_drag3d(int(i), aspect);
            }
            p.want_move = false;
            p.want_resize_edges = 0;
        }
        if (drag3d_slot_ >= 0 || rs_slot_ >= 0) {
            if (drag3d_slot_ >= 0) update_drag3d(aspect, held);
            else update_resize3d(aspect, held);
            buttons_ = held;
            input_bridge::take_raw_presses();
            return;
        }
    }

    if (target_.slot >= 0) {
        if (target_.slot != motion_slot_ || std::fabs(target_.u - last_u_) > 1e-5f ||
            std::fabs(target_.v - last_v_) > 1e-5f) {
            if (motion_slot_ >= 0 && motion_slot_ != target_.slot) {
                ipc.push(kEvPointerLeave, uint32_t(motion_slot_), 0, 0, 0, 0, 0);
            }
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
    // Clics que pulsan y sueltan entre dos ticks: se tratan como pulsado + soltado.
    const uint32_t quick = input_bridge::take_raw_presses() & ~mask & ~buttons_;
    auto press = [&](int b) {
        const uint32_t code = input_bridge::mouse_button_code(b);
        if (ui_hit.kind != ui::HitKind::None) {
            ui_click(ui_hit, b);
        } else if (ui_bar_.menu_open) {
            close_menu();  // clic fuera del menú: solo lo cierra
        } else if (target_.slot >= 0) {
            if (b == 0 && input_bridge::alt_held() && (mask & 1u)) {
                start_drag3d(target_.slot, aspect);  // Alt+arrastrar mueve la ventana por el mundo
                return;
            }
            if (b == 1 && input_bridge::alt_held() && (mask & 2u)) {
                // Alt+clic derecho y arrastrar: redimensiona desde el borde/esquina más cercano (como KWin).
                const float u = target_.u, v = target_.v;
                uint32_t edges = (u < 1.0f / 3.0f ? kEdgeLeft : (u > 2.0f / 3.0f ? kEdgeRight : 0u)) |
                                 (v < 1.0f / 3.0f ? kEdgeTop : (v > 2.0f / 3.0f ? kEdgeBottom : 0u));
                if (edges == 0) edges = kEdgeRight | kEdgeBottom;
                start_resize3d(target_.slot, edges, aspect, 2u);
                return;
            }
            const uint32_t s = uint32_t(target_.slot);
            ipc.push(kEvPointerButton, s, 0, 0, code, 1, 0);
            button_slot_[b] = target_.slot;
            if (drag_slot_ < 0) drag_slot_ = target_.slot;
            focus_3d(target_.slot);
        }
    };
    auto release = [&](int b) {
        if (button_slot_[b] >= 0) {
            ipc.push(kEvPointerButton, uint32_t(button_slot_[b]), 0, 0, input_bridge::mouse_button_code(b), 0, 0);
            button_slot_[b] = -1;
        }
    };
    for (int b = 0; b < input_bridge::kMouseButtonCount; ++b) {
        const uint32_t bit = 1u << b;
        if (quick & bit) {
            press(b);
            release(b);
        } else if (changed & bit) {
            if (mask & bit) press(b);
            else release(b);
        }
    }
    buttons_ = mask;
    bool any_held = false;
    for (int b : button_slot_) any_held = any_held || b >= 0;
    if (!any_held) drag_slot_ = -1;

    if (!input_bridge::f11_held()) {
        const int steps = wheel_steps();
        if (steps != 0) {
            if (ui_hit.kind == ui::HitKind::Tray && ui_hit.index == ui::kTrayVolume) {
                ipc.push(kEvTray, kNoSlot, 0, 0, steps < 0 ? kTrayVolumeUp : kTrayVolumeDown, 0, 0);
            } else if (ui_bar_.menu_open && ui_hit.kind != ui::HitKind::None) {
                ui_bar_.scroll += steps;
                ui_bar_.selected = std::clamp(ui_bar_.selected + steps * ui_bar_.columns(), 0, 100000);
            } else if (target_.slot >= 0) {
                ipc.push(kEvPointerAxis, uint32_t(target_.slot), 0, 0, 0, 0, float(steps));
            }
        }
    }
}

// ---------------------------------------------------------------------------------------
// Barra de tareas del modo escritorio 3D: GTA hace de escritorio
// ---------------------------------------------------------------------------------------

void SpatialManager::start_drag3d(int slot, float aspect) {
    PanelState& p = panels_[slot];
    if (!p.active || !p.basis_valid) return;
    const Vec3 dir = screen_ray(camera_, cursor_x_, cursor_y_, aspect);
    const Hit h = raycast(camera_.pos, dir, slot, true);
    drag3d_dist_ = h.slot >= 0 ? std::clamp(h.t, 0.5f, 60.0f) : length(p.basis.center - camera_.pos);
    drag3d_off_u_ = h.slot >= 0 ? h.u - 0.5f : 0.0f;
    drag3d_off_v_ = h.slot >= 0 ? h.v - 0.5f : 0.0f;
    drag3d_reanchor_ = p.anchored;
    if (p.anchored) {  // se mueve en el mundo y al soltar se vuelve a anclar donde quede
        p.pos = p.basis.center;
        yaw_pitch_from_direction(p.basis.normal, p.yaw_deg, p.pitch_deg);
        p.anchored = false;
        p.anchor_entity = 0;
    }
    // Como en un escritorio real, el cliente pierde el puntero (y el botón) durante el arrastre.
    IpcClient& ipc = IpcClient::instance();
    if (motion_slot_ >= 0) ipc.push(kEvPointerLeave, uint32_t(motion_slot_), 0, 0, 0, 0, 0);
    motion_slot_ = -1;
    for (int& b : button_slot_) {
        if (b == slot) b = -1;
    }
    drag_slot_ = -1;
    drag3d_slot_ = slot;
    focus_3d(slot);
}

void SpatialManager::update_drag3d(float aspect, uint32_t held) {
    const int s = drag3d_slot_;
    PanelState& p = panels_[s];
    if (!p.active) {
        drag3d_slot_ = -1;
        return;
    }
    // Rueda mientras se arrastra: alejar (arriba) o acercar (abajo).
    if (!input_bridge::f11_held()) {
        const int steps = wheel_steps();
        if (steps != 0) drag3d_dist_ = std::clamp(drag3d_dist_ * std::pow(1.12f, float(-steps)), 0.5f, 60.0f);
    }
    // El punto agarrado sigue al cursor a la misma distancia y la ventana mira a la cámara.
    const Vec3 dir = screen_ray(camera_, cursor_x_, cursor_y_, aspect);
    const Vec3 grab = camera_.pos + dir * drag3d_dist_;
    float yaw = 0.0f, pitch = 0.0f;
    yaw_pitch_from_direction(camera_.pos - grab, yaw, pitch);
    pitch = std::clamp(pitch, -60.0f, 60.0f);
    const float h = panel_height(p);
    const PanelBasis b = make_panel_basis(grab, direction_from_yaw_pitch(yaw, pitch), v3(0, 0, 1), p.width_m, h);
    p.pos = grab - b.right * (drag3d_off_u_ * p.width_m) + b.up * (drag3d_off_v_ * h);
    p.yaw_deg = yaw;
    p.pitch_deg = pitch;
    compute_basis(uint32_t(s));
    target_ = Hit{};
    target_.slot = s;
    target_.t = drag3d_dist_;
    target_.u = drag3d_off_u_ + 0.5f;
    target_.v = drag3d_off_v_ + 0.5f;
    if (!(held & 1u)) {
        drag3d_slot_ = -1;
        if (drag3d_reanchor_) toggle_anchor(uint32_t(s));
        else save_placement(uint32_t(s));
    }
}

void SpatialManager::start_resize3d(int slot, uint32_t edges, float aspect, uint32_t button_mask) {
    PanelState& p = panels_[slot];
    if (!p.active || !p.basis_valid || p.pixel_width == 0 || p.maximized) return;
    const Vec3 dir = screen_ray(camera_, cursor_x_, cursor_y_, aspect);
    rs_basis_ = p.basis;
    float t = 0, u = 0, v = 0;
    if (!ray_panel(camera_.pos, dir, rs_basis_, true, t, u, v)) return;
    rs_slot_ = slot;
    rs_edges_ = edges;
    rs_mask_ = button_mask;
    rs_extra_ = 1.0f;
    rs_pw_ = p.pixel_width;
    rs_ph_ = p.pixel_height;
    rs_mpp_ = p.width_m / float(p.pixel_width);
    rs_gx_ = (u - 0.5f) * rs_basis_.width_m;
    rs_gy_ = (0.5f - v) * rs_basis_.height_m;
    rs_req_w_ = int(rs_pw_);
    rs_req_h_ = int(rs_ph_);
    rs_last_ms_ = 0;
    rs_reanchor_ = p.anchored;
    if (p.anchored) {
        p.pos = p.basis.center;
        yaw_pitch_from_direction(p.basis.normal, p.yaw_deg, p.pitch_deg);
        p.anchored = false;
        p.anchor_entity = 0;
    }
    IpcClient& ipc = IpcClient::instance();
    if (motion_slot_ >= 0) ipc.push(kEvPointerLeave, uint32_t(motion_slot_), 0, 0, 0, 0, 0);
    motion_slot_ = -1;
    for (int& b : button_slot_) {
        if (b == slot) b = -1;
    }
    drag_slot_ = -1;
    focus_3d(slot);
}

// Redimensionar arrastrando un borde: el cursor se proyecta sobre el plano de la ventana, el
// tamaño en píxeles cambia (xdg configure) y el físico lo sigue; el borde opuesto no se mueve.
void SpatialManager::update_resize3d(float aspect, uint32_t held) {
    const int s = rs_slot_;
    PanelState& p = panels_[s];
    if (!p.active) {
        rs_slot_ = -1;
        return;
    }
    const Vec3 dir = screen_ray(camera_, cursor_x_, cursor_y_, aspect);
    float t = 0, u = 0, v = 0;
    PanelBasis big = rs_basis_;
    big.width_m *= 20.0f;  // plano "infinito" para no perder el cursor fuera de la ventana
    big.height_m *= 20.0f;
    if (ray_panel(camera_.pos, dir, big, true, t, u, v)) {
        const float gx = (u - 0.5f) * big.width_m, gy = (0.5f - v) * big.height_m;
        const float dx = (gx - rs_gx_) / rs_mpp_, dy = (gy - rs_gy_) / rs_mpp_;
        float nw = float(rs_pw_), nh = float(rs_ph_);
        if (rs_edges_ & kEdgeRight) nw += dx;
        else if (rs_edges_ & kEdgeLeft) nw -= dx;
        if (rs_edges_ & kEdgeBottom) nh -= dy;
        else if (rs_edges_ & kEdgeTop) nh += dy;
        // Más allá del máximo de píxeles del IPC (1920×1080) la ventana sigue creciendo en
        // tamaño físico (menos densidad); por abajo, hasta 200×120.
        nw = std::max(nw, 200.0f);
        nh = std::max(nh, 120.0f);
        rs_extra_ = std::max({1.0f, nw / float(kMaxWidth), nh / float(kMaxHeight)});
        const int w = std::clamp(int(std::lround(nw / rs_extra_)), 200, int(kMaxWidth));
        const int h = std::clamp(int(std::lround(nh / rs_extra_)), 120, int(kMaxHeight));
        const uint64_t now = GetTickCount64();
        if ((w != rs_req_w_ || h != rs_req_h_) && (now - rs_last_ms_ >= 50 || !(held & rs_mask_))) {
            IpcClient::instance().push(kEvResize, uint32_t(s), 0, 0, uint32_t(w), h, 0);
            rs_req_w_ = w;
            rs_req_h_ = h;
            rs_last_ms_ = now;
        }
    }
    // Tamaño físico = píxeles reales de la ventana × densidad inicial; borde opuesto fijo.
    p.width_m = std::clamp(rs_mpp_ * float(p.pixel_width) * rs_extra_, 0.15f, 60.0f);
    const float w_m = p.width_m, h_m = p.width_m * float(p.pixel_height) / float(std::max<uint32_t>(p.pixel_width, 1));
    const float W0 = rs_basis_.width_m, H0 = rs_basis_.height_m;
    const float cx = (rs_edges_ & kEdgeLeft) ? (W0 * 0.5f - w_m * 0.5f) : (-W0 * 0.5f + w_m * 0.5f);
    const float cy = (rs_edges_ & kEdgeTop) ? (-H0 * 0.5f + h_m * 0.5f) : (H0 * 0.5f - h_m * 0.5f);
    p.pos = rs_basis_.center + rs_basis_.right * cx + rs_basis_.up * cy;
    compute_basis(uint32_t(s));
    target_ = Hit{};
    if (!(held & rs_mask_)) {
        rs_slot_ = -1;
        if (rs_reanchor_) toggle_anchor(uint32_t(s));
        else save_placement(uint32_t(s));
    }
}

// Escritorio GTA: sin HUD de GTA (la barra de tareas lo sustituye) y sin coches de NPCs.
void SpatialManager::world_tick() {
    const Config& cfg = config();
    const bool session = session_active();
    // En el botón "Jugar" del escritorio GTA vuelven el tráfico, el HUD y la policía.
    const bool no_traffic = !cfg.traffic && (!cfg.desktop_session || session);
    if (!session && !no_traffic) return;
    if (session && cfg.hide_hud) {
        nat::hide_hud_and_radar_this_frame();
        nat::thefeed_hide_this_frame();
    }
    if (no_traffic) {
        nat::set_vehicle_density_multiplier_this_frame(0.0f);
        nat::set_random_vehicle_density_multiplier_this_frame(0.0f);
        nat::set_parked_vehicle_density_multiplier_this_frame(0.0f);
        nat::set_disable_random_trains_this_frame(true);
        const uint64_t now = GetTickCount64();
        if (now - last_clear_ms_ >= 10000 && ped_ != 0) {
            // Cada 10 s se retiran los coches que ya existían (no el del jugador).
            last_clear_ms_ = now;
            nat::set_random_boats(false);
            nat::set_garbage_trucks(false);
            const Vec3 pos = v3(nat::get_entity_coords(ped_, true));
            if (!in_vehicle_) nat::clear_area_of_vehicles(pos.x, pos.y, pos.z, 1500.0f);
        }
    }
    if (session) nat::set_max_wanted_level(0);
}

// Panel de Plasma del usuario (/dev/shm/gta_wayland_panel, del compositor).
void SpatialManager::read_panel() {
    if (app_gen_ == 0) return;
    FILE* f = std::fopen("Z:\\dev\\shm\\gta_wayland_panel", "rb");
    if (!f) return;
    ui::PanelInfo info;
    uint32_t gen = 0;
    char line[2048];
    while (std::fgets(line, sizeof(line), f)) {
        char* eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char* val = eq + 1;
        val[std::strcspn(val, "\r\n")] = '\0';
        const std::string key = line;
        if (key == "generation") gen = uint32_t(std::strtoul(val, nullptr, 10));
        else if (key == "kickoff_icon") info.kickoff_icon = std::atoi(val);
        else if (key == "switch_icon") info.switch_icon = std::atoi(val);
        else if (key == "face_icon") info.face_icon = std::atoi(val);
        else if (key == "user") info.user = ui::widen(val);
        else if (key == "showdesktop") info.showdesktop = std::atoi(val) != 0;
        else if (key == "pager") info.pager = std::atoi(val) != 0;
        else if (key == "clock24") info.clock24 = std::atoi(val) != 0;
        else if (key == "longdate") info.longdate = std::atoi(val) != 0;
        else if (key == "pinned") {
            for (char* tok = std::strtok(val, ";"); tok; tok = std::strtok(nullptr, ";")) info.pinned.push_back(std::atoi(tok));
        }
    }
    std::fclose(f);
    if (gen != app_gen_) return;  // aún de otra generación
    info.valid = true;
    panel_info_ = std::move(info);
    panel_gen_ = app_gen_;
    log_line("Panel de Plasma: %u apps ancladas", unsigned(panel_info_.pinned.size()));
}

void SpatialManager::focus_3d(int slot) {
    const uint32_t value = slot >= 0 ? uint32_t(slot) : input_bridge::kKeySink;
    if (input_bridge::key_target() != value) {
        input_bridge::set_key_target(value);
        IpcClient::instance().push(kEvFocus, slot >= 0 ? uint32_t(slot) : kNoSlot, 0, 0, 0, 0, 0);
    }
    if (slot >= 0) last_active_ = slot;
}

bool SpatialManager::in_view(uint32_t index) const {
    const PanelState& p = panels_[index];
    if (!p.placed || !p.basis_valid) return false;
    const Vec3 d = p.basis.center - camera_.pos;
    const float dist = length(d);
    return dist < 25.0f && dot(d, camera_.forward) > dist * 0.5f;  // delante y a menos de ~60°
}

void SpatialManager::open_menu() {
    ui_bar_.menu_open = true;
    ui_bar_.query.clear();
    ui_bar_.scroll = 0;
    ui_bar_.selected = 0;
    // El teclado va al buscador: ninguna ventana lo recibe mientras el menú está abierto.
    key_before_menu_ = input_bridge::key_target();
    input_bridge::set_key_target(input_bridge::kKeySink);
    input_bridge::set_text_capture(true);
    read_apps();
}

void SpatialManager::close_menu() {
    if (!ui_bar_.menu_open) return;
    ui_bar_.menu_open = false;
    input_bridge::set_text_capture(false);
    const uint32_t prev = key_before_menu_;
    key_before_menu_ = kNoSlot;
    if (desktop_) {
        const bool valid = prev < kMaxSlots && panels_[prev].active && panels_[prev].mapped;
        input_bridge::set_key_target(valid ? prev : input_bridge::kKeySink);
    }
}

void SpatialManager::handle_menu_keys() {
    wchar_t buf[64];
    const int n = input_bridge::take_text(buf, 64);
    for (int i = 0; i < n; ++i) {
        const wchar_t c = buf[i];
        if (c == 0x1B) {
            close_menu();
            return;
        } else if (c == 0x0D) {
            ui::Hit h;
            h.kind = ui::HitKind::MenuItem;
            h.index = ui_bar_.selected;
            ui_click(h, 0);
            return;
        } else if (c == 0x08) {
            if (!ui_bar_.query.empty()) ui_bar_.query.pop_back();
        } else if (c == input_bridge::kTextUp) {
            ui_bar_.selected = std::max(0, ui_bar_.selected - ui_bar_.columns());
        } else if (c == input_bridge::kTextDown) {
            ui_bar_.selected += ui_bar_.columns();
        } else if (c == input_bridge::kTextLeft) {
            ui_bar_.selected = std::max(0, ui_bar_.selected - 1);
        } else if (c == input_bridge::kTextRight) {
            ui_bar_.selected += 1;
        } else if (c >= 0x20 && ui_bar_.query.size() < 40) {
            ui_bar_.query.push_back(c);
        }
    }
}

void SpatialManager::ui_click(const ui::Hit& hit, int button) {
    IpcClient& ipc = IpcClient::instance();
    switch (hit.kind) {
        case ui::HitKind::Start:
            if (button != 0) return;
            if (ui_bar_.menu_open) close_menu();
            else open_menu();
            return;
        case ui::HitKind::MenuItem: {
            if (button != 0) return;
            const auto& list = ui_bar_.filtered();
            if (hit.index < 0 || hit.index >= int(list.size())) return;
            const int app = list[size_t(hit.index)];
            if (app < 0) {
                ipc.push(kEvSpawn, kNoSlot, 0, 0, kSpawnTerminal, 0, 0);
                notify("Abriendo terminal…");
            } else if (size_t(app) < app_names_.size()) {
                ipc.push(kEvSpawn, app_gen_, 0, 0, kSpawnApp, app, 0);
                char name[128];
                WideCharToMultiByte(CP_UTF8, 0, app_names_[size_t(app)].c_str(), -1, name, sizeof(name), nullptr, nullptr);
                notify("Abriendo %s…", name);
            }
            close_menu();
            return;
        }
        case ui::HitKind::Window: {
            const int s = hit.index;
            if (s < 0 || s >= int(kMaxSlots) || !panels_[s].active) return;
            PanelState& p = panels_[s];
            if (ui_bar_.menu_open) close_menu();
            if (button == 2) {  // botón central: cerrar
                ipc.push(kEvClose, uint32_t(s), 0, 0, 0, 0, 0);
                return;
            }
            if (button != 0) return;
            if (p.minimized) {
                p.minimized = false;  // vuelve donde estaba (las ventanas no se mueven solas)
                focus_3d(s);
            } else if (input_bridge::key_target() == uint32_t(s)) {
                p.minimized = true;  // clic en la activa: minimizar (como en Windows)
                if (target_.slot == s) target_ = Hit{};
                focus_3d(-1);
            } else {
                focus_3d(s);
            }
            return;
        }
        case ui::HitKind::Task:
            if (ui_bar_.menu_open) close_menu();
            task_click(hit.index, button);
            return;
        case ui::HitKind::Pager:
            if (button == 0 && hit.index == 1) switch_to_normal();
            return;
        case ui::HitKind::ShowDesktop:
            if (button == 0) toggle_show_desktop();
            return;
        case ui::HitKind::Section:
            if (button == 0) ui_bar_.section = hit.index;
            return;
        case ui::HitKind::Switch:
            if (button == 0) switch_to_normal();
            return;
        case ui::HitKind::Play:
            if (button == 0) toggle_play_mode();
            return;
        case ui::HitKind::Tray:
            if (button != 0) return;
            if (hit.index == ui::kTrayVolume) ipc.push(kEvTray, kNoSlot, 0, 0, kTrayMute, 0, 0);
            else if (hit.index == ui::kTrayBluetooth) ipc.push(kEvTray, kNoSlot, 0, 0, kTrayBluetooth, 0, 0);
            else if (hit.index == ui::kTrayNotifications && !last_notice_.empty()) {
                ui_bar_.toast(last_notice_.c_str(), GetTickCount64());
                notices_ = 0;
            }
            return;
        default:
            if (ui_bar_.menu_open && hit.kind == ui::HitKind::Taskbar) close_menu();
            return;
    }
}

bool SpatialManager::session_active() const { return config().desktop_session; }

void SpatialManager::toggle_play_mode() {
    // "Jugar": la barra, sin HUD ni tráfico, se queda igual; solo vuelve el control del personaje
    // (y de la cámara). La tecla de escritorio devuelve el cursor a la barra y las ventanas.
    if (!desktop_) {
        enter_desktop();
        return;
    }
    exit_desktop(false);
    notify("A jugar: %s vuelve al escritorio", config().key_desktop_name);
    log_line("Botón Jugar: control al personaje");
}

void SpatialManager::read_tray() {
    FILE* f = std::fopen("Z:\\dev\\shm\\gta_wayland_tray", "rb");
    if (!f) return;
    ui::TrayInfo t;
    char line[512];
    while (std::fgets(line, sizeof(line), f)) {
        char* eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char* val = eq + 1;
        val[std::strcspn(val, "\r\n")] = '\0';
        const std::string key = line;
        if (key == "volume") t.volume = std::atoi(val);
        else if (key == "muted") t.muted = std::atoi(val) != 0;
        else if (key == "net") t.net = std::strcmp(val, "wired") == 0 ? 1 : (std::strcmp(val, "wifi") == 0 ? 2 : 0);
        else if (key == "net_name") t.net_name = ui::widen(val);
        else if (key == "wifi_signal") t.wifi_signal = std::atoi(val);
        else if (key == "bt_present") t.bt_present = std::atoi(val) != 0;
        else if (key == "bt_on") t.bt_on = std::atoi(val) != 0;
        else if (key == "layout") t.layout = ui::widen(val);
    }
    std::fclose(f);
    t.valid = true;
    tray_info_ = std::move(t);
}

void SpatialManager::switch_to_normal() {
    close_menu();
    if (desktop_) exit_desktop(false);
    IpcClient::instance().push(kEvSpawn, kNoSlot, 0, 0, kSpawnSwitchDesktop, 0, 0);
    log_line("Cambio al escritorio normal");
}

void SpatialManager::toggle_show_desktop() {
    uint32_t visible = 0;
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        const PanelState& p = panels_[i];
        if (p.active && p.mapped && !p.minimized) visible |= 1u << i;
    }
    if (visible) {
        for (uint32_t i = 0; i < kMaxSlots; ++i) {
            if (visible & (1u << i)) panels_[i].minimized = true;
        }
        show_desktop_mask_ = visible;
        focus_3d(-1);
    } else {
        for (uint32_t i = 0; i < kMaxSlots; ++i) {
            if ((show_desktop_mask_ & (1u << i)) && panels_[i].active) panels_[i].minimized = false;
        }
        show_desktop_mask_ = 0;
    }
}

void SpatialManager::task_click(int index, int button) {
    const auto& tasks = ui_bar_.tasks();
    if (index < 0 || size_t(index) >= tasks.size()) return;
    const ui::PanelTask t = tasks[size_t(index)];
    IpcClient& ipc = IpcClient::instance();
    if (t.is_switch) {
        if (button == 0) switch_to_normal();
        return;
    }
    if (button == 2) {  // central: cerrar la ventana de la app
        if (!t.slots.empty()) ipc.push(kEvClose, t.slots.front(), 0, 0, 0, 0, 0);
        return;
    }
    if (button != 0) return;
    if (t.slots.empty()) {
        if (t.app >= 0 && size_t(t.app) < app_names_.size()) {
            ipc.push(kEvSpawn, app_gen_, 0, 0, kSpawnApp, t.app, 0);
            char name[128];
            WideCharToMultiByte(CP_UTF8, 0, app_names_[size_t(t.app)].c_str(), -1, name, sizeof(name), nullptr, nullptr);
            notify("Abriendo %s…", name);
        }
        return;
    }
    if (t.active && !t.all_minimized) {  // la activa: minimizar sus ventanas (como en Plasma)
        for (uint32_t s : t.slots) panels_[s].minimized = true;
        if (target_.slot >= 0 && panels_[target_.slot].minimized) target_ = Hit{};
        focus_3d(-1);
        return;
    }
    for (uint32_t s : t.slots) panels_[s].minimized = false;
    // Las ventanas se quedan en el sitio del mapa donde se abrieron o se dejaron (para traerla
    // delante está la tecla de invocar).
    focus_3d(int(t.slots.front()));
}

void SpatialManager::read_apps() {
    IpcClient& ipc = IpcClient::instance();
    IpcClient::Reader reader(ipc);
    uint8_t* base = reader.base();
    if (!base) return;
    const uint32_t* seq_ptr = reinterpret_cast<const uint32_t*>(base + kAppTableOffset);
    const uint32_t* count_ptr = seq_ptr + 1;
    for (int attempt = 0; attempt < 8; ++attempt) {
        const uint32_t s1 = load_acquire(seq_ptr);
        if (s1 & 1u) continue;
        if (s1 == app_gen_ && !app_names_.empty()) return;  // sin cambios
        const uint32_t count = std::min(load_relaxed(count_ptr), kMaxApps);
        std::vector<std::wstring> names;
        names.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            char tmp[kAppNameSize + 1] = {};
            std::memcpy(tmp, base + kAppTableOffset + kAppTableHeaderSize + i * kAppNameSize, kAppNameSize);
            names.push_back(ui::widen(tmp));
        }
        fence_acquire();
        if (load_relaxed(seq_ptr) == s1) {
            app_names_ = std::move(names);
            app_gen_ = s1;
            log_line("Menú Inicio: %u aplicaciones (generación %u)", count, s1);
            return;
        }
    }
}

// Iconos que rasteriza el compositor (/dev/shm/gta_wayland_icons, visto por la unidad Z: de Wine).
void SpatialManager::read_icons() {
    if (app_gen_ == 0) return;
    FILE* f = std::fopen("Z:\\dev\\shm\\gta_wayland_icons", "rb");
    if (!f) return;
    uint32_t head[4] = {};
    std::vector<ui::Icon> icons;
    bool ok = std::fread(head, sizeof(head), 1, f) == 1 && std::memcmp(head, "GTIC", 4) == 0 && head[1] == app_gen_ &&
              head[3] == uint32_t(ui::kIconSize) && head[2] <= kMaxApps + 8;
    if (ok) {
        std::vector<uint8_t> flags(head[2]);
        ok = head[2] == 0 || std::fread(flags.data(), 1, flags.size(), f) == flags.size();
        const size_t n = size_t(ui::kIconSize) * ui::kIconSize;
        for (uint32_t i = 0; ok && i < head[2]; ++i) {
            ui::Icon px(n);
            ok = std::fread(px.data(), 4, n, f) == n;
            if (!flags[i]) px.clear();
            icons.push_back(std::move(px));
        }
    }
    std::fclose(f);
    if (!ok) return;  // aún de otra generación: se reintenta
    app_icons_ = std::move(icons);
    icons_gen_ = app_gen_;
    int with_icon = 0;
    for (const auto& ic : app_icons_) with_icon += ic.empty() ? 0 : 1;
    log_line("Iconos de aplicaciones: %d de %u", with_icon, unsigned(app_icons_.size()));
}

void SpatialManager::update_taskbar() {
    const Config& cfg = config();
    ui_bar_.shown = ready_ && !flat_ && (desktop_ || session_active());
    ui_bar_.play_mode = !desktop_;
    ui_bar_.tray = &tray_info_;
    ui_bar_.notifications = notices_;
    if (desktop_key_set_ == false) {
        // Nombre legible de la tecla configurada (INSERT → Insert).
        std::string k = config().key_desktop_name;
        for (size_t i = 1; i < k.size(); ++i) k[i] = char(std::tolower(static_cast<unsigned char>(k[i])));
        ui_bar_.desktop_key = ui::widen(k.c_str());
        desktop_key_set_ = true;
    }
    ui_bar_.plasma = cfg.taskbar_plasma;
    ui_bar_.panel = &panel_info_;
    if (!desktop_) ui_bar_.hover = ui::Hit{};  // sin cursor no hay nada bajo el ratón
    ui_bar_.screen_w = int(screen_w());
    ui_bar_.screen_h = int(screen_h());
    if (ui_bar_.shown) {
        const uint64_t now = GetTickCount64();
        if (now - last_apps_ms_ >= 2000) {
            last_apps_ms_ = now;
            read_apps();
        }
        if (icons_gen_ != app_gen_) read_icons();
        if (panel_gen_ != app_gen_) read_panel();
        if (now - last_tray_ms_ >= 1000) {
            last_tray_ms_ = now;
            read_tray();
        }
        ui_bar_.apps = &app_names_;
        ui_bar_.icons = &app_icons_;
        ui_bar_.apps_generation = app_gen_ ^ (icons_gen_ << 16);
        ui_bar_.windows.clear();
        const uint32_t key = input_bridge::key_target();
        for (uint32_t i = 0; i < kMaxSlots; ++i) {
            const PanelState& p = panels_[i];
            if (!p.active || !p.mapped) continue;
            ui::TaskWindow w;
            w.slot = i;
            w.title = ui::widen(p.title);
            w.app = p.app_index;
            w.focused = key == i && !p.minimized;
            w.minimized = p.minimized;
            ui_bar_.windows.push_back(std::move(w));
        }
    }
    ui_bar_.update();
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
    } else if (desktop_ && flat_) {
        p.desk_scale = std::clamp(desk_rect(index).scale * factor, 0.3f, 2.0f);
        desk_clamp(index);
    } else {
        p.width_m = std::clamp(p.width_m * factor, 0.15f, 60.0f);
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
    if (hotkeys & kHotkeyStart) {
        // Tecla Inicio: entra en modo escritorio si hace falta y abre/cierra el menú Inicio.
        if (!desktop_) {
            enter_desktop();
            if (desktop_ && !flat_) open_menu();
        } else if (!flat_) {
            if (ui_bar_.menu_open) close_menu();
            else open_menu();
        }
    }
    if ((hotkeys & kHotkeyF10) && desktop_ && flat_) {
        hotkeys &= ~uint32_t(kHotkeyF10);
        const int s = active_slot();
        if (s < 0) {
            ipc.push(kEvSpawn, kNoSlot, 0, 0, kSpawnTerminal, 0, 0);
            log_line("Escritorio: abriendo terminal");
        } else {
            panels_[s].minimized = false;
            raise(s);
            desk_focus(s);
        }
    }
    if ((hotkeys & kHotkeyF12) && desktop_ && flat_) hotkeys &= ~uint32_t(kHotkeyF12);  // sin sentido en 2D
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
    snap.near_clip = near_clip_;
    snap.far_clip = far_clip_;
    if (desktop_ && flat_ && ready_) {
        snap.flat_desktop = true;
        snap.taskbar_height = kTaskbarHeight;
        const uint32_t key_slot = input_bridge::key_target();
        for (int k = 0; k < z_count_; ++k) {
            const uint32_t i = uint32_t(z_order_[k]);
            const PanelState& p = panels_[i];
            if (!p.active || !p.mapped || p.minimized || p.pixel_width == 0 || p.pixel_height == 0) continue;
            const DeskRect r = desk_rect(i);
            DeskWindow& d = snap.desk[snap.desk_count++];
            d.slot = i;
            d.generation = p.generation;
            d.x = r.x;
            d.y = r.y;
            d.w = r.w;
            d.h = r.h;
            d.focused = key_slot == i;
        }
        build_taskbar(snap.task, snap.task_count);
        snap.screen_cursor_visible = true;
        snap.screen_cursor_x = cursor_x_;
        snap.screen_cursor_y = cursor_y_;
        SceneBuffer::instance().publish(snap);
        return;
    }
    const uint32_t key_slot = input_bridge::key_target();
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        const PanelState& p = panels_[i];
        if (!ready_ || !p.active || !p.mapped || !p.placed || !p.basis_valid || p.minimized) continue;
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
        update_taskbar();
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
    if (desktop_) {
        if (flat_) handle_flat_desktop();
        else handle_desktop();
    }

    world_tick();
    update_taskbar();
    publish_snapshot();
}

// ---------------------------------------------------------------------------------------
// Escritorio plano: las ventanas en 2D a resolución nativa sobre un fondo que tapa el juego
// (y su HUD), con barra de tareas. Coordenadas en píxeles del back buffer.
// ---------------------------------------------------------------------------------------

SpatialManager::DeskRect SpatialManager::desk_rect(uint32_t index) const {
    const PanelState& p = panels_[index];
    DeskRect r;
    if (p.pixel_width == 0 || p.pixel_height == 0) return r;
    const float sw = screen_w();
    const float work_h = screen_h() - kTaskbarHeight;
    const float pw = float(p.pixel_width), ph = float(p.pixel_height);
    const float fit = std::min(sw / pw, work_h / ph);
    if (p.maximized) {
        r.scale = std::min(1.0f, fit);
        r.w = std::round(pw * r.scale);
        r.h = std::round(ph * r.scale);
        r.x = std::round((sw - r.w) * 0.5f);
        r.y = 0.0f;
        return r;
    }
    r.scale = std::min(p.desk_scale, fit);
    r.w = std::round(pw * r.scale);
    r.h = std::round(ph * r.scale);
    r.x = std::round(p.desk_cx - r.w * 0.5f);
    r.y = std::round(p.desk_cy - r.h * 0.5f);
    return r;
}

void SpatialManager::desk_clamp(uint32_t index) {
    PanelState& p = panels_[index];
    const DeskRect r = desk_rect(index);
    if (r.w <= 0.0f) return;
    const float sw = screen_w();
    const float work_h = screen_h() - kTaskbarHeight;
    // La barra de título siempre accesible: arriba dentro de la pantalla y al menos 80 px
    // de ventana visibles en horizontal.
    if (r.y < 0.0f) p.desk_cy -= r.y;
    else if (r.y > work_h - 40.0f) p.desk_cy -= r.y - (work_h - 40.0f);
    if (r.x + r.w < 80.0f) p.desk_cx += 80.0f - (r.x + r.w);
    else if (r.x > sw - 80.0f) p.desk_cx -= r.x - (sw - 80.0f);
}

void SpatialManager::desk_place_new(uint32_t index) {
    PanelState& p = panels_[index];
    int placed = 0;
    for (uint32_t j = 0; j < kMaxSlots; ++j) {
        if (j != index && panels_[j].active && panels_[j].desk_placed) ++placed;
    }
    // En cascada desde el centro del área de trabajo.
    const float k = float(placed % 6);
    p.desk_scale = 1.0f;
    p.desk_cx = screen_w() * 0.5f - 80.0f + k * 32.0f;
    p.desk_cy = (screen_h() - kTaskbarHeight) * 0.5f - 60.0f + k * 28.0f;
    p.desk_placed = true;
    desk_clamp(index);
}

void SpatialManager::sync_z_order() {
    int order[kMaxSlots];
    int n = 0;
    bool seen[kMaxSlots] = {};
    for (int k = 0; k < z_count_; ++k) {
        const int i = z_order_[k];
        if (i >= 0 && i < int(kMaxSlots) && panels_[i].active && panels_[i].mapped && !seen[i]) {
            order[n++] = i;
            seen[i] = true;
        }
    }
    for (int i = 0; i < int(kMaxSlots); ++i) {
        if (!seen[i] && panels_[i].active && panels_[i].mapped) order[n++] = i;  // nuevas, encima
    }
    std::memcpy(z_order_, order, sizeof(int) * size_t(n));
    z_count_ = n;
}

void SpatialManager::raise(int slot) {
    sync_z_order();
    int k = 0;
    while (k < z_count_ && z_order_[k] != slot) ++k;
    if (k == z_count_) return;
    for (; k + 1 < z_count_; ++k) z_order_[k] = z_order_[k + 1];
    z_order_[z_count_ - 1] = slot;
}

int SpatialManager::top_visible(int exclude) const {
    for (int k = z_count_ - 1; k >= 0; --k) {
        const int i = z_order_[k];
        const PanelState& p = panels_[i];
        if (i != exclude && p.active && p.mapped && !p.minimized) return i;
    }
    return -1;
}

void SpatialManager::desk_focus(int slot) {
    IpcClient& ipc = IpcClient::instance();
    const uint32_t current = input_bridge::key_target();
    if (slot < 0) {
        // Sin ventana con foco el teclado se sigue capturando: no debe llegar a GTA ni a los mods.
        if (current != input_bridge::kKeySink) {
            input_bridge::set_key_target(input_bridge::kKeySink);
            ipc.push(kEvFocus, kNoSlot, 0, 0, 0, 0, 0);
        }
        return;
    }
    if (current != uint32_t(slot)) {
        input_bridge::set_key_target(uint32_t(slot));
        ipc.push(kEvFocus, uint32_t(slot), 0, 0, 0, 0, 0);
    }
    last_active_ = slot;
}

int SpatialManager::desk_hit(float mx, float my, float& u, float& v) const {
    for (int k = z_count_ - 1; k >= 0; --k) {
        const int i = z_order_[k];
        const PanelState& p = panels_[i];
        if (!p.active || !p.mapped || p.minimized) continue;
        const DeskRect r = desk_rect(uint32_t(i));
        if (r.w <= 0.0f || mx < r.x || my < r.y || mx >= r.x + r.w || my >= r.y + r.h) continue;
        u = (mx - r.x) / r.w;
        v = (my - r.y) / r.h;
        return i;
    }
    return -1;
}

void SpatialManager::build_taskbar(TaskItem* items, uint32_t& count) const {
    count = 0;
    int windows[kMaxSlots];
    int n = 0;
    for (int i = 0; i < int(kMaxSlots); ++i) {
        if (panels_[i].active && panels_[i].mapped) windows[n++] = i;
    }
    const float total = kTaskLauncherWidth + float(n) * (kTaskItemWidth + kTaskGap);
    float x = std::round((screen_w() - total) * 0.5f);
    const float y = std::round(screen_h() - kTaskbarHeight + (kTaskbarHeight - kTaskItemHeight) * 0.5f);
    const uint32_t key_slot = input_bridge::key_target();

    TaskItem& launcher = items[count++];
    launcher.slot = kNoSlot;
    launcher.x = x;
    launcher.y = y;
    launcher.w = kTaskLauncherWidth;
    launcher.h = kTaskItemHeight;
    launcher.hovered = hover_task_ == 0;
    x += kTaskLauncherWidth + kTaskGap;

    for (int k = 0; k < n; ++k) {
        const PanelState& p = panels_[windows[k]];
        TaskItem& t = items[count];
        t.slot = uint32_t(windows[k]);
        t.generation = p.generation;
        t.x = x;
        t.y = y;
        t.w = kTaskItemWidth;
        t.h = kTaskItemHeight;
        t.focused = key_slot == t.slot && !p.minimized;
        t.minimized = p.minimized;
        t.hovered = hover_task_ == int(count);
        ++count;
        x += kTaskItemWidth + kTaskGap;
    }
}

int SpatialManager::task_hit(float mx, float my) const {
    TaskItem items[kMaxSlots + 1];
    uint32_t count = 0;
    build_taskbar(items, count);
    for (uint32_t k = 0; k < count; ++k) {
        const TaskItem& t = items[k];
        if (mx >= t.x && my >= t.y && mx < t.x + t.w && my < t.y + t.h) return int(k);
    }
    return -1;
}

void SpatialManager::taskbar_click(int item) {
    TaskItem items[kMaxSlots + 1];
    uint32_t count = 0;
    build_taskbar(items, count);
    if (item < 0 || item >= int(count)) return;
    const TaskItem& t = items[item];
    if (t.slot == kNoSlot) {
        IpcClient::instance().push(kEvSpawn, kNoSlot, 0, 0, kSpawnTerminal, 0, 0);
        log_line("Escritorio: abriendo terminal");
        return;
    }
    const int s = int(t.slot);
    PanelState& p = panels_[s];
    if (!p.minimized && input_bridge::key_target() == t.slot && top_visible() == s) {
        p.minimized = true;  // clic en la ventana activa: minimizar (como en KDE)
        desk_focus(top_visible());
    } else {
        p.minimized = false;
        raise(s);
        desk_focus(s);
    }
}

void SpatialManager::start_wm_drag(int slot, WmDrag kind, uint32_t edges, float mx, float my) {
    PanelState& p = panels_[slot];
    if (p.maximized) return;  // las maximizadas no se mueven ni se redimensionan a mano
    IpcClient& ipc = IpcClient::instance();
    wm_drag_ = kind;
    wm_slot_ = slot;
    wm_edges_ = edges;
    wm_start_mx_ = mx;
    wm_start_my_ = my;
    wm_start_cx_ = p.desk_cx;
    wm_start_cy_ = p.desk_cy;
    wm_start_rect_ = desk_rect(uint32_t(slot));
    wm_start_pw_ = p.pixel_width;
    wm_start_ph_ = p.pixel_height;
    wm_req_w_ = int(p.pixel_width);
    wm_req_h_ = int(p.pixel_height);
    wm_last_resize_ms_ = 0;
    // Como en un compositor real, el cliente pierde el puntero durante el arrastre (y con él
    // el botón pulsado): no se le envía el soltado.
    if (motion_slot_ >= 0) ipc.push(kEvPointerLeave, uint32_t(motion_slot_), 0, 0, 0, 0, 0);
    motion_slot_ = -1;
    for (int& b : button_slot_) {
        if (b == slot) b = -1;
    }
    drag_slot_ = -1;
    raise(slot);
    desk_focus(slot);
}

void SpatialManager::publish_work_area() {
    const uint32_t w = uint32_t(screen_w());
    const uint32_t h = uint32_t(screen_h() - kTaskbarHeight);
    if (w == work_w_ && h == work_h_) return;
    IpcClient& ipc = IpcClient::instance();
    IpcClient::Reader reader(ipc);
    if (uint8_t* base = reader.base()) {
        store_release(&header(base)->work_width, w);
        store_release(&header(base)->work_height, h);
        work_w_ = w;
        work_h_ = h;
    }
}

void SpatialManager::handle_flat_desktop() {
    IpcClient& ipc = IpcClient::instance();
    nat::disable_all_control_actions(nat::kPadPlayer);
    nat::disable_all_control_actions(nat::kPadCamera);
    nat::disable_all_control_actions(nat::kPadFrontend);
    nat::invalidate_idle_cam();
    nat::invalidate_cinematic_vehicle_idle_mode();
    // El fondo ya tapa el juego; además se ocultan HUD, radar, feed y ayudas para que no
    // queden en cola ni se dibujen encima de nada.
    nat::hide_hud_and_radar_this_frame();
    nat::thefeed_hide_this_frame();
    nat::hide_help_text_this_frame();
    publish_work_area();

    const float sw = screen_w();
    const float sh = screen_h();
    const float work_h = sh - kTaskbarHeight;
    move_cursor(sw / sh);
    const float mx = cursor_x_ * (sw - 1.0f);
    const float my = cursor_y_ * (sh - 1.0f);

    sync_z_order();
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        PanelState& p = panels_[i];
        if (!p.active || !p.mapped || p.pixel_width == 0) continue;
        if (!p.desk_placed) desk_place_new(i);
        if (p.pending_focus) {
            p.pending_focus = false;
            p.minimized = false;
            raise(int(i));
            desk_focus(int(i));
        }
        if (p.want_minimize) {
            p.want_minimize = false;
            p.minimized = true;
            if (input_bridge::key_target() == i) desk_focus(top_visible());
        }
    }

    const uint32_t mask = input_bridge::poll_mouse_buttons();
    const bool left = (mask & 1u) != 0;

    // Peticiones del cliente (arrastrar la barra de título o un borde con decoraciones del
    // cliente): solo valen mientras el botón izquierdo siga pulsado sobre esa ventana.
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        PanelState& p = panels_[i];
        if (!p.want_move && p.want_resize_edges == 0) continue;
        if (wm_drag_ == WmDrag::None && left && button_slot_[0] == int(i)) {
            if (p.want_resize_edges != 0) start_wm_drag(int(i), WmDrag::Resize, p.want_resize_edges, mx, my);
            else start_wm_drag(int(i), WmDrag::Move, 0, mx, my);
        }
        p.want_move = false;
        p.want_resize_edges = 0;
    }

    if (wm_drag_ != WmDrag::None) {
        PanelState& p = panels_[wm_slot_];
        const uint64_t now = GetTickCount64();
        if (!p.active) {
            wm_drag_ = WmDrag::None;
        } else if (wm_drag_ == WmDrag::Move) {
            p.desk_cx = wm_start_cx_ + (mx - wm_start_mx_);
            p.desk_cy = wm_start_cy_ + (my - wm_start_my_);
            desk_clamp(uint32_t(wm_slot_));
        } else {
            const float s = std::max(wm_start_rect_.scale, 0.05f);
            const float dx = (mx - wm_start_mx_) / s;
            const float dy = (my - wm_start_my_) / s;
            float nw = float(wm_start_pw_), nh = float(wm_start_ph_);
            if (wm_edges_ & kEdgeRight) nw += dx;
            else if (wm_edges_ & kEdgeLeft) nw -= dx;
            if (wm_edges_ & kEdgeBottom) nh += dy;
            else if (wm_edges_ & kEdgeTop) nh -= dy;
            const int w = std::clamp(int(std::lround(nw)), 320, int(kMaxWidth));
            const int h = std::clamp(int(std::lround(nh)), 200, int(kMaxHeight));
            if ((w != wm_req_w_ || h != wm_req_h_) && (now - wm_last_resize_ms_ >= 50 || !left)) {
                ipc.push(kEvResize, uint32_t(wm_slot_), 0, 0, uint32_t(w), h, 0);
                wm_req_w_ = w;
                wm_req_h_ = h;
                wm_last_resize_ms_ = now;
            }
            // El borde opuesto al arrastrado se queda quieto con el tamaño real de la ventana.
            const DeskRect& r0 = wm_start_rect_;
            const float cw = float(p.pixel_width) * s, ch = float(p.pixel_height) * s;
            const float x0 = (wm_edges_ & kEdgeLeft) ? r0.x + r0.w - cw : r0.x;
            const float y0 = (wm_edges_ & kEdgeTop) ? r0.y + r0.h - ch : r0.y;
            p.desk_scale = s;
            p.desk_cx = x0 + cw * 0.5f;
            p.desk_cy = y0 + ch * 0.5f;
        }
        if (!left) {
            wm_drag_ = WmDrag::None;
            wm_slot_ = -1;
        }
        buttons_ = mask;
        target_ = Hit{};
        return;
    }

    // Qué hay bajo el cursor.
    target_ = Hit{};
    hover_task_ = -1;
    float u = 0.0f, v = 0.0f;
    int hit = -1;
    if (drag_slot_ >= 0 && panels_[drag_slot_].active) {
        // Botón pulsado sobre una ventana: los movimientos siguen yendo a ella (selección de texto).
        const DeskRect r = desk_rect(uint32_t(drag_slot_));
        if (r.w > 0.0f) {
            u = std::clamp((mx - r.x) / r.w, 0.0f, 1.0f);
            v = std::clamp((my - r.y) / r.h, 0.0f, 1.0f);
            hit = drag_slot_;
        }
    } else if (my >= work_h) {
        hover_task_ = task_hit(mx, my);
    } else {
        hit = desk_hit(mx, my, u, v);
    }
    if (hit >= 0) {
        target_.slot = hit;
        target_.u = u;
        target_.v = v;
        if (hit != motion_slot_ || std::fabs(u - last_u_) > 1e-5f || std::fabs(v - last_v_) > 1e-5f) {
            if (motion_slot_ >= 0 && motion_slot_ != hit) ipc.push(kEvPointerLeave, uint32_t(motion_slot_), 0, 0, 0, 0, 0);
            ipc.push(kEvPointerMotion, uint32_t(hit), u, v, 0, 0, 0);
            motion_slot_ = hit;
            last_u_ = u;
            last_v_ = v;
        }
    } else if (motion_slot_ >= 0) {
        ipc.push(kEvPointerLeave, uint32_t(motion_slot_), 0, 0, 0, 0, 0);
        motion_slot_ = -1;
    }

    const uint32_t changed = mask ^ buttons_;
    // Clics que pulsan y sueltan entre dos ticks (no se ven sondeando el estado): pulsado + soltado.
    const uint32_t quick = input_bridge::take_raw_presses() & ~mask & ~buttons_;
    bool dragging = false;
    auto press = [&](int b) {
        const uint32_t code = input_bridge::mouse_button_code(b);
        if (hover_task_ >= 0) {
            if (b == 0) taskbar_click(hover_task_);
        } else if (target_.slot >= 0) {
            const int s = target_.slot;
            if (b == 0 && input_bridge::alt_held() && (mask & 1u)) {
                start_wm_drag(s, WmDrag::Move, 0, mx, my);  // Alt+arrastrar mueve cualquier ventana
                dragging = true;
                return;
            }
            raise(s);
            desk_focus(s);
            ipc.push(kEvPointerButton, uint32_t(s), 0, 0, code, 1, 0);
            button_slot_[b] = s;
            if (drag_slot_ < 0) drag_slot_ = s;
        }
    };
    auto release = [&](int b) {
        if (button_slot_[b] >= 0) {
            ipc.push(kEvPointerButton, uint32_t(button_slot_[b]), 0, 0, input_bridge::mouse_button_code(b), 0, 0);
            button_slot_[b] = -1;
        }
    };
    for (int b = 0; b < input_bridge::kMouseButtonCount && !dragging; ++b) {
        const uint32_t bit = 1u << b;
        if (quick & bit) {
            press(b);
            release(b);
        } else if (changed & bit) {
            if (mask & bit) press(b);
            else release(b);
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
