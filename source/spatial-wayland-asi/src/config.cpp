#include "config.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

Config g_config;
SRWLOCK g_log_lock = SRWLOCK_INIT;
FILE* g_log = nullptr;

float read_float(const char* ini, const char* key, float fallback, float lo, float hi) {
    char buf[64] = {};
    GetPrivateProfileStringA("General", key, "", buf, sizeof(buf), ini);
    if (buf[0] == '\0') return fallback;
    char* end = nullptr;
    float v = std::strtof(buf, &end);
    if (end == buf) return fallback;
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return v;
}

int read_int(const char* ini, const char* key, int fallback, int lo, int hi) {
    int v = static_cast<int>(GetPrivateProfileIntA("General", key, fallback, ini));
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return v;
}

}  // namespace

const Config& config() { return g_config; }

void load_config(HMODULE module) {
    char path[MAX_PATH] = {};
    DWORD len = GetModuleFileNameA(module, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        std::strcpy(path, ".\\SpatialWayland.asi");
    }
    char* slash = std::strrchr(path, '\\');
    if (slash) slash[1] = '\0';

    char ini[MAX_PATH + 32];
    char log_path[MAX_PATH + 32];
    std::snprintf(ini, sizeof(ini), "%sSpatialWayland.ini", path);
    std::snprintf(log_path, sizeof(log_path), "%sSpatialWayland.log", path);

    AcquireSRWLockExclusive(&g_log_lock);
    if (!g_log) g_log = std::fopen(log_path, "w");
    ReleaseSRWLockExclusive(&g_log_lock);

    Config c;
    c.camera_latency_frames = read_int(ini, "CameraLatencyFrames", c.camera_latency_frames, 0, 3);
    c.mouse_sensitivity = read_float(ini, "MouseSensitivity", c.mouse_sensitivity, 0.005f, 5.0f);
    c.default_width_m = read_float(ini, "DefaultWidthMeters", c.default_width_m, 0.25f, 25.0f);
    c.spawn_distance_m = read_float(ini, "SpawnDistance", c.spawn_distance_m, 0.5f, 20.0f);
    c.spawn_height_m = read_float(ini, "SpawnHeight", c.spawn_height_m, -2.0f, 5.0f);
    c.opacity = read_float(ini, "Opacity", c.opacity, 0.1f, 1.0f);
    c.cursor_scale = read_float(ini, "CursorScale", c.cursor_scale, 0.25f, 8.0f);
    c.max_ray_distance_m = read_float(ini, "MaxRayDistance", c.max_ray_distance_m, 5.0f, 5000.0f);
    c.notifications = read_int(ini, "Notifications", 1, 0, 1) != 0;
    g_config = c;

    log_line("SpatialWayland cargado. ini=%s latency=%d sens=%.2f width=%.2fm dist=%.2fm", ini,
             c.camera_latency_frames, c.mouse_sensitivity, c.default_width_m, c.spawn_distance_m);
}

void log_line(const char* fmt, ...) {
    AcquireSRWLockExclusive(&g_log_lock);
    if (g_log) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        std::fprintf(g_log, "[%02u:%02u:%02u.%03u] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        va_list args;
        va_start(args, fmt);
        std::vfprintf(g_log, fmt, args);
        va_end(args);
        std::fputc('\n', g_log);
        std::fflush(g_log);
    }
    ReleaseSRWLockExclusive(&g_log_lock);
}

void close_log() {
    AcquireSRWLockExclusive(&g_log_lock);
    if (g_log) {
        std::fclose(g_log);
        g_log = nullptr;
    }
    ReleaseSRWLockExclusive(&g_log_lock);
}
