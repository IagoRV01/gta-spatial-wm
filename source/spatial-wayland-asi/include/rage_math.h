// rage_math.h — matemáticas del motor RAGE y conversión a matrices Direct3D.
//
// Mundo RAGE: dextrógiro, Z arriba, Y = norte (heading 0), X = este.
// GET_GAMEPLAY_CAM_ROT(2) devuelve (x = pitch, y = roll, z = yaw) en grados, orden de
// rotación 2 = Z·X·Y: R = Rz(yaw) · Rx(pitch) · Ry(roll) aplicado a la base local de la
// cámara (X = derecha, Y = adelante, Z = arriba). Por tanto:
//   adelante = (-sin(yaw)·cos(pitch),  cos(yaw)·cos(pitch),  sin(pitch))
// El FOV de RAGE es vertical, en grados.
//
// Espacio de vista D3D (zurdo: x derecha, y arriba, z hacia dentro de la pantalla): se
// obtiene proyectando sobre (derecha, arriba, adelante). Ese cambio de base tiene
// determinante -1 y es exactamente el que convierte el mundo dextrógiro en vista zurda,
// sin espejar la imagen. La traslación se aplica en CPU (render relativo a la cámara)
// para conservar precisión float lejos del origen del mapa.
#pragma once

// DirectXMath oficial de Microsoft (third_party/DirectXMath, lo descarga `make deps`).
// OJO: mingw-w64 trae un <directxmath.h> que es solo un stub con los tipos XMFLOAT*; el
// Makefile pone third_party/DirectXMath/Inc delante para que se use el completo.
#include <DirectXMath.h>
#ifndef XM_CALLCONV
#error "Se cargó el stub de DirectXMath de mingw-w64: ejecuta 'make deps'"
#endif

#include <cmath>

#include "shv.h"

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

inline Vec3 v3(float x, float y, float z) { return Vec3{x, y, z}; }
inline Vec3 v3(const Vector3& v) { return Vec3{v.x, v.y, v.z}; }
inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator-(Vec3 a) { return {-a.x, -a.y, -a.z}; }
inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float length(Vec3 a) { return std::sqrt(dot(a, a)); }
inline Vec3 normalize(Vec3 a, Vec3 fallback = {0, 1, 0}) {
    float l = length(a);
    return l > 1e-6f ? a * (1.0f / l) : fallback;
}

constexpr float kPi = 3.14159265358979323846f;
inline float deg2rad(float d) { return d * (kPi / 180.0f); }
inline float rad2deg(float r) { return r * (180.0f / kPi); }

struct CameraBasis {
    Vec3 pos;
    Vec3 right;
    Vec3 forward;
    Vec3 up;
    float fov_y_deg = 50.0f;
};

// Base de la cámara a partir de GET_*_CAM_ROT(2).
CameraBasis camera_from_rotation(Vec3 pos, Vec3 rot_deg, float fov_y_deg);

// Dirección "adelante" para un yaw/pitch en grados (misma convención que la cámara).
Vec3 direction_from_yaw_pitch(float yaw_deg, float pitch_deg);
void yaw_pitch_from_direction(Vec3 dir, float& yaw_deg, float& pitch_deg);

// Rayo desde la cámara a través de un punto de pantalla (sx, sy) ∈ [0,1], origen arriba-izquierda.
Vec3 screen_ray(const CameraBasis& cam, float sx, float sy, float aspect);

// Plano de ventana: `facing` es la normal hacia el espectador; `right`/`up` son los ejes
// que ve quien lo mira de frente (u crece hacia `right`, v crece hacia -`up`).
struct PanelBasis {
    Vec3 center;
    Vec3 right;
    Vec3 up;
    Vec3 normal;
    float width_m = 1.0f;
    float height_m = 1.0f;
};

PanelBasis make_panel_basis(Vec3 center, Vec3 facing, Vec3 up_reference, float width_m, float height_m);

// Intersección rayo/plano. Devuelve t (distancia) y (u, v) ∈ [0,1] si cae dentro
// (o fuera, recortado, si clamp_to_panel es true).
bool ray_panel(Vec3 origin, Vec3 dir, const PanelBasis& p, bool clamp_to_panel, float& t, float& u, float& v);

// Matrices fila (row-vector) listas para HLSL `row_major`.
DirectX::XMMATRIX view_matrix_camera_relative(const CameraBasis& cam);
DirectX::XMMATRIX projection_matrix(float fov_y_deg, float aspect, float z_near, float z_far);
DirectX::XMMATRIX panel_world_matrix_camera_relative(const PanelBasis& p, Vec3 cam_pos);
