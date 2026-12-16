#include "rage_math.h"

#include <algorithm>

using namespace DirectX;

CameraBasis camera_from_rotation(Vec3 pos, Vec3 rot_deg, float fov_y_deg) {
    const float p = deg2rad(rot_deg.x);  // pitch
    const float r = deg2rad(rot_deg.y);  // roll
    const float y = deg2rad(rot_deg.z);  // yaw
    const float sp = std::sin(p), cp = std::cos(p);
    const float sr = std::sin(r), cr = std::cos(r);
    const float sy = std::sin(y), cy = std::cos(y);

    CameraBasis c;
    c.pos = pos;
    // R = Rz(yaw)·Rx(pitch)·Ry(roll) aplicado a X, Y, Z locales.
    c.right = v3(cr * cy - sr * sp * sy, cr * sy + sr * sp * cy, -sr * cp);
    c.forward = v3(-sy * cp, cy * cp, sp);
    c.up = v3(sr * cy + cr * sp * sy, sr * sy - cr * sp * cy, cr * cp);
    c.fov_y_deg = (fov_y_deg > 1.0f && fov_y_deg < 170.0f) ? fov_y_deg : 50.0f;
    return c;
}

Vec3 direction_from_yaw_pitch(float yaw_deg, float pitch_deg) {
    const float y = deg2rad(yaw_deg), p = deg2rad(pitch_deg);
    return v3(-std::sin(y) * std::cos(p), std::cos(y) * std::cos(p), std::sin(p));
}

void yaw_pitch_from_direction(Vec3 dir, float& yaw_deg, float& pitch_deg) {
    Vec3 d = normalize(dir);
    yaw_deg = rad2deg(std::atan2(-d.x, d.y));
    pitch_deg = rad2deg(std::asin(std::clamp(d.z, -1.0f, 1.0f)));
}

Vec3 screen_ray(const CameraBasis& cam, float sx, float sy, float aspect) {
    const float t = std::tan(deg2rad(cam.fov_y_deg) * 0.5f);
    const float ndc_x = sx * 2.0f - 1.0f;
    const float ndc_y = 1.0f - sy * 2.0f;
    return normalize(cam.forward + cam.right * (ndc_x * t * aspect) + cam.up * (ndc_y * t), cam.forward);
}

PanelBasis make_panel_basis(Vec3 center, Vec3 facing, Vec3 up_reference, float width_m, float height_m) {
    PanelBasis b;
    b.center = center;
    b.normal = normalize(facing);
    const Vec3 view_dir = -b.normal;  // dirección en la que mira quien está frente al panel
    Vec3 right = cross(view_dir, normalize(up_reference, v3(0, 0, 1)));
    if (length(right) < 1e-4f) {
        // Panel horizontal (mirando arriba/abajo): usa el eje Y del mundo como referencia.
        right = cross(view_dir, v3(0, 1, 0));
    }
    b.right = normalize(right, v3(1, 0, 0));
    b.up = normalize(cross(b.right, view_dir), v3(0, 0, 1));
    b.width_m = width_m;
    b.height_m = height_m;
    return b;
}

bool ray_panel(Vec3 origin, Vec3 dir, const PanelBasis& p, bool clamp_to_panel, float& t, float& u, float& v) {
    const float denom = dot(dir, p.normal);
    if (std::fabs(denom) < 1e-6f) return false;
    t = dot(p.center - origin, p.normal) / denom;
    if (t <= 0.0f) return false;
    const Vec3 hit = origin + dir * t;
    const Vec3 local = hit - p.center;
    u = dot(local, p.right) / p.width_m + 0.5f;
    v = 0.5f - dot(local, p.up) / p.height_m;
    if (clamp_to_panel) {
        u = std::clamp(u, 0.0f, 1.0f);
        v = std::clamp(v, 0.0f, 1.0f);
        return true;
    }
    return u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f;
}

XMMATRIX view_matrix_camera_relative(const CameraBasis& c) {
    // v_vista = (dot(v, right), dot(v, up), dot(v, forward)) con v relativo a la cámara.
    return XMMATRIX(c.right.x, c.up.x, c.forward.x, 0.0f,
                    c.right.y, c.up.y, c.forward.y, 0.0f,
                    c.right.z, c.up.z, c.forward.z, 0.0f,
                    0.0f, 0.0f, 0.0f, 1.0f);
}

XMMATRIX projection_matrix(float fov_y_deg, float aspect, float z_near, float z_far) {
    return XMMatrixPerspectiveFovLH(deg2rad(fov_y_deg), aspect, z_near, z_far);
}

XMMATRIX panel_world_matrix_camera_relative(const PanelBasis& p, Vec3 cam_pos) {
    // Quad local: x ∈ [-0.5, 0.5] (derecha), y ∈ [-0.5, 0.5] (arriba), z = 0.
    const Vec3 rx = p.right * p.width_m;
    const Vec3 uy = p.up * p.height_m;
    const Vec3 c = p.center - cam_pos;
    return XMMATRIX(rx.x, rx.y, rx.z, 0.0f,
                    uy.x, uy.y, uy.z, 0.0f,
                    p.normal.x, p.normal.y, p.normal.z, 0.0f,
                    c.x, c.y, c.z, 1.0f);
}
