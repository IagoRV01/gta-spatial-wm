#include "input_bridge.h"

#include <atomic>
#include <cstring>

#include "config.h"
#include "gta_wayland_ipc.h"
#include "ipc_client.h"

using namespace gtwl;

namespace input_bridge {
namespace {

std::atomic<uint32_t> g_hotkeys{0};
std::atomic<bool> g_f11{false};
std::atomic<uint32_t> g_key_target{kNoSlot};
std::atomic<int> g_raw_dx{0};
std::atomic<int> g_raw_dy{0};
std::atomic<bool> g_raw_seen{false};
std::atomic<uint32_t> g_raw_presses{0};
std::atomic<bool> g_text_capture{false};
SRWLOCK g_text_lock = SRWLOCK_INIT;
wchar_t g_text[64];
int g_text_count = 0;

void push_text(wchar_t c) {
    AcquireSRWLockExclusive(&g_text_lock);
    if (g_text_count < 64) g_text[g_text_count++] = c;
    ReleaseSRWLockExclusive(&g_text_lock);
}

// Filtro de AltGr: Windows (y Wine) envían AltGr como Ctrl izquierdo sintético + Alt
// derecho. Si se reenviara ese Ctrl, xkb vería Ctrl+AltGr y en una terminal "AltGr+2"
// (@ en teclado español) se convertiría en Ctrl+@ (NUL). Se retiene el Ctrl izquierdo
// unos milisegundos: si llega Alt derecho, se descarta; si no, se envía.
SRWLOCK g_filter_lock = SRWLOCK_INIT;
bool g_ctrl_pending = false;
uint64_t g_ctrl_pending_since = 0;
uint32_t g_ctrl_pending_code = 0;
uint32_t g_ctrl_pending_slot = kNoSlot;
bool g_ctrl_swallowed = false;  // el Ctrl en curso era sintético: descartar también su soltado
constexpr uint64_t kAltGrWindowMs = 25;

constexpr BYTE kScanLCtrl = 0x1D;
constexpr BYTE kScanAlt = 0x38;

uint32_t encode_key(DWORD vk, BYTE scan, BOOL extended) {
    return uint32_t(scan) | (extended ? kKeyExtendedFlag : 0u) | ((uint32_t(vk) & 0xFFu) << kKeyVkShift);
}

void send_key(uint32_t slot, uint32_t code, bool pressed) {
    IpcClient::instance().push(kEvKey, slot, 0.0f, 0.0f, code, pressed ? 1 : 0, 0.0f);
}

// Debe llamarse con g_filter_lock tomado.
void flush_pending_locked() {
    if (g_ctrl_pending) {
        g_ctrl_pending = false;
        send_key(g_ctrl_pending_slot, g_ctrl_pending_code, true);
    }
}

// ---- Captura del teclado en modo escritorio ----
HWND g_game_wnd = nullptr;
WNDPROC g_prev_proc = nullptr;
bool g_wnd_unicode = true;
// Teclas cuya pulsación se quedó la captura: su soltado tampoco debe llegar a otros mods,
// aunque ya se haya vuelto al modo juego. Solo se toca en el hilo de ventana.
bool g_captured_down[256] = {};

LRESULT CALLBACK capture_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

BOOL CALLBACK find_game_window(HWND hwnd, LPARAM out) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId() || GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;
    char cls[64] = {};
    GetClassNameA(hwnd, cls, sizeof(cls));
    HWND* result = reinterpret_cast<HWND*>(out);
    if (std::strcmp(cls, "grcWindow") == 0) {
        *result = hwnd;
        return FALSE;
    }
    if (*result == nullptr && IsWindowVisible(hwnd)) *result = hwnd;  // reserva si no hay grcWindow
    return TRUE;
}

}  // namespace

void on_keyboard(DWORD key, WORD /*repeats*/, BYTE scan_code, BOOL is_extended, BOOL /*is_with_alt*/,
                 BOOL was_down_before, BOOL is_up_now) {
    const bool pressed = !is_up_now;
    const bool repeat = pressed && was_down_before;

    // ---- Teclas rápidas ([Hotkeys] del .ini): nunca se reenvían al compositor ----
    const Config& cfg = config();
    if (key == cfg.key_scale) {
        g_f11.store(pressed, std::memory_order_release);
        return;
    }
    if (key == cfg.key_start) {
        if (pressed && !repeat) g_hotkeys.fetch_or(kHotkeyStart, std::memory_order_acq_rel);
        return;
    }
    if (key == cfg.key_desktop || key == cfg.key_summon || key == cfg.key_anchor) {
        if (pressed && !repeat) {
            uint32_t bit = 0;
            const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            if (key == cfg.key_desktop) {
                // Ctrl+F9/F10 son atajos globales de KWin (Present Windows): no llegan al juego.
                bit = shift ? kHotkeyClose : kHotkeyF9;
            } else if (key == cfg.key_anchor) {
                bit = kHotkeyF12;
            } else if (shift) {
                bit = kHotkeyF10Shift;
            } else {
                bit = kHotkeyF10;
            }
            g_hotkeys.fetch_or(bit, std::memory_order_acq_rel);
        }
        return;
    }

    const uint32_t slot = g_key_target.load(std::memory_order_acquire);
    if (slot == kNoSlot) return;  // modo juego: el teclado es de GTA
    if (repeat) return;           // la repetición la hace el cliente Wayland (repeat_info)
    if (slot >= kMaxSlots) return;  // escritorio sin ventana con foco: se traga

    const uint32_t code = encode_key(key, scan_code, is_extended);
    const bool is_lctrl = scan_code == kScanLCtrl && !is_extended;
    const bool is_ralt = scan_code == kScanAlt && is_extended;

    AcquireSRWLockExclusive(&g_filter_lock);
    if (is_lctrl && pressed) {
        flush_pending_locked();
        g_ctrl_pending = true;
        g_ctrl_pending_since = GetTickCount64();
        g_ctrl_pending_code = code;
        g_ctrl_pending_slot = slot;
        g_ctrl_swallowed = false;
    } else if (is_lctrl && !pressed) {
        if (g_ctrl_pending) {
            // Pulsación muy corta: envía pulsado + soltado.
            flush_pending_locked();
            send_key(slot, code, false);
        } else if (g_ctrl_swallowed) {
            g_ctrl_swallowed = false;
        } else {
            send_key(slot, code, false);
        }
    } else {
        if (is_ralt && pressed && g_ctrl_pending) {
            g_ctrl_pending = false;  // Ctrl sintético de AltGr: descartado
            g_ctrl_swallowed = true;
        } else {
            flush_pending_locked();
        }
        send_key(slot, code, pressed);
    }
    ReleaseSRWLockExclusive(&g_filter_lock);
}

void flush_pending(uint64_t now_ms) {
    AcquireSRWLockExclusive(&g_filter_lock);
    if (g_ctrl_pending && now_ms - g_ctrl_pending_since >= kAltGrWindowMs) {
        flush_pending_locked();
    }
    ReleaseSRWLockExclusive(&g_filter_lock);
}

namespace {

LRESULT CALLBACK capture_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    const bool desktop = g_key_target.load(std::memory_order_acquire) != kNoSlot;
    switch (msg) {
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP: {
            const BYTE vk = BYTE(wp & 0xFF);
            const bool up = ((lp >> 31) & 1) != 0;
            if (desktop && !up && g_text_capture.load(std::memory_order_acquire)) {
                if (vk == VK_UP) push_text(kTextUp);
                else if (vk == VK_DOWN) push_text(kTextDown);
                else if (vk == VK_LEFT) push_text(kTextLeft);
                else if (vk == VK_RIGHT) push_text(kTextRight);
            }
            if (desktop || (up && g_captured_down[vk])) {
                g_captured_down[vk] = !up;
                on_keyboard(DWORD(wp), WORD(lp & 0xFFFF), BYTE((lp >> 16) & 0xFF), BOOL((lp >> 24) & 1),
                            BOOL((lp >> 29) & 1), BOOL((lp >> 30) & 1), BOOL(up));
                return 0;
            }
            break;
        }
        case WM_INPUT: {
            // Solo se lee (GetRawInputData se puede llamar varias veces): GTA lo sigue recibiendo.
            RAWINPUT raw;
            UINT size = sizeof(raw);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) !=
                    UINT(-1) &&
                raw.header.dwType == RIM_TYPEMOUSE) {
                const USHORT f = raw.data.mouse.usButtonFlags;
                const uint32_t down = ((f & RI_MOUSE_LEFT_BUTTON_DOWN) ? 1u : 0u) | ((f & RI_MOUSE_RIGHT_BUTTON_DOWN) ? 2u : 0u) |
                                      ((f & RI_MOUSE_MIDDLE_BUTTON_DOWN) ? 4u : 0u) | ((f & RI_MOUSE_BUTTON_4_DOWN) ? 8u : 0u) |
                                      ((f & RI_MOUSE_BUTTON_5_DOWN) ? 16u : 0u);
                if (down) g_raw_presses.fetch_or(down, std::memory_order_relaxed);
                if (!(raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                    g_raw_dx.fetch_add(raw.data.mouse.lLastX, std::memory_order_relaxed);
                    g_raw_dy.fetch_add(raw.data.mouse.lLastY, std::memory_order_relaxed);
                    g_raw_seen.store(true, std::memory_order_release);
                }
            }
            break;
        }
        case WM_CHAR:
            if (desktop && g_text_capture.load(std::memory_order_acquire)) push_text(wchar_t(wp));
            if (desktop) return 0;
            break;
        case WM_SYSCHAR:
        case WM_DEADCHAR:
        case WM_SYSDEADCHAR:
            if (desktop) return 0;
            break;
        default:
            break;
    }
    return g_wnd_unicode ? CallWindowProcW(g_prev_proc, hwnd, msg, wp, lp)
                         : CallWindowProcA(g_prev_proc, hwnd, msg, wp, lp);
}

}  // namespace

void install_keyboard_capture() {
    if (g_prev_proc) return;
    HWND wnd = nullptr;
    EnumWindows(find_game_window, reinterpret_cast<LPARAM>(&wnd));
    if (!wnd) {
        log_line("Aviso: no se encontró la ventana del juego; el teclado del modo escritorio también llega a otros mods");
        return;
    }
    g_wnd_unicode = IsWindowUnicode(wnd) != FALSE;
    LONG_PTR prev = g_wnd_unicode
                        ? SetWindowLongPtrW(wnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(capture_proc))
                        : SetWindowLongPtrA(wnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(capture_proc));
    if (prev == 0) {
        log_line("Aviso: no se pudo enganchar la ventana del juego (error %lu)", GetLastError());
        return;
    }
    g_prev_proc = reinterpret_cast<WNDPROC>(prev);
    g_game_wnd = wnd;
    log_line("Teclado del modo escritorio capturado en la ventana %p (%s)", static_cast<void*>(wnd),
             g_wnd_unicode ? "W" : "A");
}

void remove_keyboard_capture() {
    if (!g_prev_proc || !g_game_wnd) return;
    // Solo se restaura si nadie ha subclasado la ventana después de nosotros.
    const LONG_PTR current = g_wnd_unicode ? GetWindowLongPtrW(g_game_wnd, GWLP_WNDPROC)
                                           : GetWindowLongPtrA(g_game_wnd, GWLP_WNDPROC);
    if (current == reinterpret_cast<LONG_PTR>(capture_proc)) {
        if (g_wnd_unicode) {
            SetWindowLongPtrW(g_game_wnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_prev_proc));
        } else {
            SetWindowLongPtrA(g_game_wnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_prev_proc));
        }
        g_prev_proc = nullptr;
        g_game_wnd = nullptr;
    }
}

bool take_raw_mouse(int& dx, int& dy) {
    dx = g_raw_dx.exchange(0, std::memory_order_relaxed);
    dy = g_raw_dy.exchange(0, std::memory_order_relaxed);
    return g_raw_seen.load(std::memory_order_acquire);
}

uint32_t take_raw_presses() {
    uint32_t mask = g_raw_presses.exchange(0, std::memory_order_relaxed);
    if (GetSystemMetrics(SM_SWAPBUTTON)) {
        const uint32_t l = mask & 1u, r = (mask >> 1) & 1u;
        mask = (mask & ~3u) | (l << 1) | r;
    }
    return mask;
}

void set_text_capture(bool on) {
    g_text_capture.store(on, std::memory_order_release);
    AcquireSRWLockExclusive(&g_text_lock);
    g_text_count = 0;
    ReleaseSRWLockExclusive(&g_text_lock);
}

int take_text(wchar_t* out, int cap) {
    AcquireSRWLockExclusive(&g_text_lock);
    const int n = g_text_count < cap ? g_text_count : cap;
    for (int i = 0; i < n; ++i) out[i] = g_text[i];
    for (int i = n; i < g_text_count; ++i) g_text[i - n] = g_text[i];
    g_text_count -= n;
    ReleaseSRWLockExclusive(&g_text_lock);
    return n;
}

uint32_t take_hotkeys() { return g_hotkeys.exchange(0, std::memory_order_acq_rel); }
bool f11_held() { return g_f11.load(std::memory_order_acquire); }
bool shift_held() { return (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0; }
bool alt_held() { return (GetAsyncKeyState(VK_MENU) & 0x8000) != 0; }

void set_key_target(uint32_t slot) {
    const uint32_t previous = g_key_target.exchange(slot, std::memory_order_acq_rel);
    if (previous != slot) {
        AcquireSRWLockExclusive(&g_filter_lock);
        g_ctrl_pending = false;
        g_ctrl_swallowed = false;
        ReleaseSRWLockExclusive(&g_filter_lock);
    }
}

uint32_t key_target() { return g_key_target.load(std::memory_order_acquire); }

uint32_t poll_mouse_buttons() {
    static const int kVks[kMouseButtonCount] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
    uint32_t mask = 0;
    for (int i = 0; i < kMouseButtonCount; ++i) {
        if (GetAsyncKeyState(kVks[i]) & 0x8000) mask |= 1u << i;
    }
    // Respeta el intercambio de botones configurado en Windows/Wine.
    if (GetSystemMetrics(SM_SWAPBUTTON)) {
        const uint32_t l = mask & 1u, r = (mask >> 1) & 1u;
        mask = (mask & ~3u) | (l << 1) | r;
    }
    return mask;
}

uint32_t mouse_button_code(int index) {
    static const uint32_t kCodes[kMouseButtonCount] = {kBtnLeft, kBtnRight, kBtnMiddle, kBtnSide, kBtnExtra};
    return (index >= 0 && index < kMouseButtonCount) ? kCodes[index] : kBtnLeft;
}

}  // namespace input_bridge
