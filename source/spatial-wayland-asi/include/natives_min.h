// natives_min.h — los nativos de GTA V que usa el plugin, con sus hashes originales
// (ScriptHookV traduce los hashes clásicos a los de la versión del juego en ejecución).
// SOLO se pueden llamar desde el hilo de script (la función registrada con scriptRegister).
#pragma once

#include "shv.h"

namespace nat {

using Entity = int;
using Ped = int;
using Vehicle = int;

// ---- PLAYER / PED ----
inline Ped player_ped_id() { return shv::invoke<int>(0xD80958FC74E988A6ull); }
inline int player_id() { return shv::invoke<int>(0x4F8644AF03D0E0D6ull); }
inline bool is_player_control_on(int player) { return shv::invoke<int>(0x49C32D60007AFA47ull, player) != 0; }
inline bool is_ped_in_any_vehicle(Ped ped, bool at_get_in) {
    return shv::invoke<int>(0x997ABD671D25CA0Bull, ped, static_cast<int>(at_get_in)) != 0;
}
inline Vehicle get_vehicle_ped_is_in(Ped ped, bool last_vehicle) {
    return shv::invoke<int>(0x9A9112A0FE9A4713ull, ped, static_cast<int>(last_vehicle));
}

// ---- ENTITY ----
inline bool does_entity_exist(Entity entity) { return shv::invoke<int>(0x7239B21A38F536BAull, entity) != 0; }
inline Vector3 get_entity_coords(Entity entity, bool alive) {
    return shv::invoke<Vector3>(0x3FEF770D40960D5Aull, entity, static_cast<int>(alive));
}
inline Vector3 get_offset_from_entity_in_world_coords(Entity entity, float x, float y, float z) {
    return shv::invoke<Vector3>(0x1899F328B0E12848ull, entity, x, y, z);
}

// ---- CAM ----
inline Vector3 get_gameplay_cam_coord() { return shv::invoke<Vector3>(0x14D6F5678D8F1B37ull); }
inline Vector3 get_gameplay_cam_rot(int rotation_order) { return shv::invoke<Vector3>(0x837765A25378F0BBull, rotation_order); }
inline float get_gameplay_cam_fov() { return shv::invoke<float>(0x65019750A0324133ull); }
inline bool is_gameplay_cam_rendering() { return shv::invoke<int>(0x39B5D1B10383F0C8ull) != 0; }
inline Vector3 get_final_rendered_cam_coord() { return shv::invoke<Vector3>(0xA200EB1EE790F448ull); }
inline Vector3 get_final_rendered_cam_rot(int rotation_order) {
    return shv::invoke<Vector3>(0x5B4E4C817FCC2DFBull, rotation_order);
}
inline float get_final_rendered_cam_fov() { return shv::invoke<float>(0x80EC114669DAEFF4ull); }
inline float get_final_rendered_cam_near_clip() { return shv::invoke<float>(0xD0082607100D7193ull); }
inline float get_final_rendered_cam_far_clip() { return shv::invoke<float>(0xDFC8CBC606FDB0FCull); }
inline bool is_screen_faded_in() { return shv::invoke<int>(0x5A859503B0C08678ull) != 0; }
// Impiden que GTA active la cámara cinemática de inactividad (a pie / en vehículo).
inline void invalidate_idle_cam() { shv::invoke<void>(0xF4F2C0D4EE209E20ull); }
inline void invalidate_cinematic_vehicle_idle_mode() { shv::invoke<void>(0x9E4CFFF989258472ull); }

// ---- PAD ----
inline void disable_all_control_actions(int pad) { shv::invoke<void>(0x5F4B6931816E599Bull, pad); }
inline void disable_control_action(int pad, int control, bool disable_related) {
    shv::invoke<void>(0xFE99B66D079CF6BCull, pad, control, static_cast<int>(disable_related));
}
inline float get_disabled_control_normal(int pad, int control) {
    return shv::invoke<float>(0x11E65974A982637Cull, pad, control);
}
inline bool is_disabled_control_just_pressed(int pad, int control) {
    return shv::invoke<int>(0x91AEF906BCA88877ull, pad, control) != 0;
}

// ---- Tráfico (escritorio GTA) ----
inline void set_vehicle_density_multiplier_this_frame(float m) { shv::invoke<void>(0x245A6883D966D537ull, m); }
inline void set_random_vehicle_density_multiplier_this_frame(float m) { shv::invoke<void>(0xB3B3359379FE77D3ull, m); }
inline void set_parked_vehicle_density_multiplier_this_frame(float m) { shv::invoke<void>(0xEAE6DCC7EEE3DB1Dull, m); }
inline void set_disable_random_trains_this_frame(bool b) { shv::invoke<void>(0xD4B8E3D1917BC86Bull, int(b)); }
inline void set_random_boats(bool b) { shv::invoke<void>(0x84436EC293B1415Full, int(b)); }
inline void set_garbage_trucks(bool b) { shv::invoke<void>(0x2AFD795EEAC8D30Dull, int(b)); }
inline void clear_area_of_vehicles(float x, float y, float z, float radius) {
    shv::invoke<void>(0x01C7B9B38428AEB6ull, x, y, z, radius, 0, 0, 0, 0, 0, 0, 0);
}
inline void set_max_wanted_level(int level) { shv::invoke<void>(0xAA5F02DB48D704B9ull, level); }

// ---- HUD ----
inline void hide_hud_and_radar_this_frame() { shv::invoke<void>(0x719FF505F097FD20ull); }
inline void thefeed_hide_this_frame() { shv::invoke<void>(0x25F87B30C382FCA7ull); }
inline void hide_help_text_this_frame() { shv::invoke<void>(0xD46923FC481CA285ull); }
inline bool is_pause_menu_active() { return shv::invoke<int>(0xB0034A223497FFCBull) != 0; }
inline void begin_text_command_thefeed_post(const char* text_label) {
    shv::invoke<void>(0x202709F4C58A0424ull, text_label);
}
inline void add_text_component_substring_player_name(const char* text) {
    shv::invoke<void>(0x6C188BE134E074AAull, text);
}
inline int end_text_command_thefeed_post_ticker(bool blink, bool show_in_brief) {
    return shv::invoke<int>(0x2ED7843F8F801023ull, static_cast<int>(blink), static_cast<int>(show_in_brief));
}

// ---- Controles (eControl) ----
constexpr int kPadPlayer = 0;
constexpr int kPadCamera = 1;
constexpr int kPadFrontend = 2;

constexpr int INPUT_LOOK_LR = 1;
constexpr int INPUT_LOOK_UD = 2;
constexpr int INPUT_WEAPON_WHEEL_NEXT = 14;
constexpr int INPUT_WEAPON_WHEEL_PREV = 15;
constexpr int INPUT_SELECT_NEXT_WEAPON = 16;
constexpr int INPUT_SELECT_PREV_WEAPON = 17;
constexpr int INPUT_CURSOR_SCROLL_UP = 241;
constexpr int INPUT_CURSOR_SCROLL_DOWN = 242;
constexpr int INPUT_PREV_WEAPON = 261;
constexpr int INPUT_NEXT_WEAPON = 262;

}  // namespace nat
