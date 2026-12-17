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

struct NamedKey {
    const char* name;
    unsigned vk;
};

constexpr NamedKey kNamedKeys[] = {
    {"INSERT", 0x2D}, {"DELETE", 0x2E}, {"HOME", 0x24},   {"END", 0x23},
    {"PAGEUP", 0x21}, {"PAGEDOWN", 0x22}, {"PAUSE", 0x13}, {"SCROLLLOCK", 0x91},
    {"BACKSPACE", 0x08}, {"TAB", 0x09}, {"CAPSLOCK", 0x14}, {"APPS", 0x5D}, {"MENU", 0x5D},
};

// "F1".."F24", "A".."Z", "0".."9", "NUMPAD0".."NUMPAD9", nombres de kNamedKeys o "0x7A".
// Devuelve 0 si no se reconoce.
unsigned parse_key(const char* text) {
    char up[24] = {};
    size_t n = 0;
    for (const char* p = text; *p && n + 1 < sizeof(up); ++p) {
        if (*p == ' ' || *p == '\t') continue;
        up[n++] = (*p >= 'a' && *p <= 'z') ? char(*p - 32) : *p;
    }
    if (n == 0) return 0;
    if (n > 2 && up[0] == '0' && up[1] == 'X') {
        char* end = nullptr;
        unsigned long v = std::strtoul(up + 2, &end, 16);
        return (end && *end == '\0' && v > 0 && v < 0xFF) ? unsigned(v) : 0;
    }
    if (n == 1 && ((up[0] >= 'A' && up[0] <= 'Z') || (up[0] >= '0' && up[0] <= '9'))) return unsigned(up[0]);
    if (up[0] == 'F' && n <= 3) {
        char* end = nullptr;
        long f = std::strtol(up + 1, &end, 10);
        if (end && *end == '\0' && f >= 1 && f <= 24) return unsigned(0x70 + f - 1);
        return 0;
    }
    if (n == 7 && std::strncmp(up, "NUMPAD", 6) == 0 && up[6] >= '0' && up[6] <= '9') return unsigned(0x60 + up[6] - '0');
    for (const NamedKey& k : kNamedKeys) {
        if (std::strcmp(up, k.name) == 0) return k.vk;
    }
    return 0;
}

unsigned read_key(const char* ini, const char* key, unsigned fallback, char* name_out, size_t name_size) {
    char buf[32] = {};
    GetPrivateProfileStringA("Hotkeys", key, "", buf, sizeof(buf), ini);
    // Los comentarios ";" al final de la línea no los quita GetPrivateProfileString.
    if (char* semi = std::strchr(buf, ';')) *semi = '\0';
    for (size_t i = std::strlen(buf); i > 0 && (buf[i - 1] == ' ' || buf[i - 1] == '\t'); --i) buf[i - 1] = '\0';
    if (buf[0] == '\0') return fallback;
    const unsigned vk = parse_key(buf);
    if (vk == 0) {
        log_line("Aviso: tecla no reconocida %s=%s, se usa la de por defecto", key, buf);
        return fallback;
    }
    if (name_out) std::snprintf(name_out, name_size, "%s", buf);
    return vk;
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
    const Config defaults;
    c.key_desktop = read_key(ini, "DesktopMode", c.key_desktop, c.key_desktop_name, sizeof(c.key_desktop_name));
    c.key_summon = read_key(ini, "Summon", c.key_summon, nullptr, 0);
    c.key_scale = read_key(ini, "Scale", c.key_scale, nullptr, 0);
    c.key_anchor = read_key(ini, "Anchor", c.key_anchor, nullptr, 0);
    c.key_start = read_key(ini, "StartMenu", c.key_start, nullptr, 0);
    const unsigned keys[5] = {c.key_desktop, c.key_summon, c.key_scale, c.key_anchor, c.key_start};
    bool duplicated = false;
    for (int i = 0; i < 5; ++i) {
        for (int j = i + 1; j < 5; ++j) duplicated |= keys[i] == keys[j];
    }
    if (duplicated) {
        log_line("Aviso: teclas rápidas repetidas en [Hotkeys]; se usan F9/F10/F11/F12");
        c.key_desktop = defaults.key_desktop;
        c.key_summon = defaults.key_summon;
        c.key_scale = defaults.key_scale;
        c.key_anchor = defaults.key_anchor;
        c.key_start = defaults.key_start;
        std::snprintf(c.key_desktop_name, sizeof(c.key_desktop_name), "%s", defaults.key_desktop_name);
    }
    {
        char style[16] = {};
        GetPrivateProfileStringA("Desktop", "Style", "3d", style, sizeof(style), ini);
        c.desktop_flat = style[0] == 'f' || style[0] == 'F' || style[0] == 'p' || style[0] == 'P';
        c.hide_hud = GetPrivateProfileIntA("Desktop", "HideHud", 1, ini) != 0;
        c.occlusion = GetPrivateProfileIntA("World", "Occlusion", 1, ini) != 0;
        char marker[MAX_PATH + 32];
        std::snprintf(marker, sizeof(marker), "%sSpatialWayland.escritorio", path);
        c.desktop_session = GetFileAttributesA(marker) != INVALID_FILE_ATTRIBUTES ||
                            GetPrivateProfileIntA("Desktop", "Session", 0, ini) != 0;
        char bar[16] = {};
        GetPrivateProfileStringA("Desktop", "Taskbar", c.desktop_session ? "plasma" : "dock", bar, sizeof(bar), ini);
        c.taskbar_plasma = bar[0] == 'p' || bar[0] == 'P';
        c.traffic = GetPrivateProfileIntA("World", "Traffic", c.desktop_session ? 0 : 1, ini) != 0;
        c.bezel = GetPrivateProfileIntA("World", "Bezel", 1, ini) != 0;
        GetPrivateProfileStringA("Desktop", "Wallpaper", "auto", c.wallpaper, sizeof(c.wallpaper), ini);
        if (char* semi = std::strchr(c.wallpaper, ';')) *semi = '\0';
        for (size_t i = std::strlen(c.wallpaper); i > 0 && (c.wallpaper[i - 1] == ' ' || c.wallpaper[i - 1] == '\t'); --i) {
            c.wallpaper[i - 1] = '\0';
        }
        if (c.wallpaper[0] == '\0') std::snprintf(c.wallpaper, sizeof(c.wallpaper), "auto");
    }
    g_config = c;

    log_line("SpatialWayland cargado. ini=%s latency=%d sens=%.2f width=%.2fm dist=%.2fm teclas=0x%02X/0x%02X/0x%02X/0x%02X "
             "escritorio=%s fondo=%s sesion=%d barra=%s trafico=%d",
             ini, c.camera_latency_frames, c.mouse_sensitivity, c.default_width_m, c.spawn_distance_m, c.key_desktop,
             c.key_summon, c.key_scale, c.key_anchor, c.desktop_flat ? "plano" : "3d", c.wallpaper, c.desktop_session ? 1 : 0,
             c.taskbar_plasma ? "plasma" : "dock", c.traffic ? 1 : 0);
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
