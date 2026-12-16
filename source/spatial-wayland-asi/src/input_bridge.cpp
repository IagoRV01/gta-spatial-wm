#include "input_bridge.h"

#include <atomic>

#include "gta_wayland_ipc.h"
#include "ipc_client.h"

using namespace gtwl;

namespace input_bridge {
namespace {

std::atomic<uint32_t> g_hotkeys{0};
std::atomic<bool> g_f11{false};
std::atomic<uint32_t> g_key_target{kNoSlot};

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

constexpr DWORD kVkF9 = 0x78, kVkF10 = 0x79, kVkF11 = 0x7A, kVkF12 = 0x7B;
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

}  // namespace

void on_keyboard(DWORD key, WORD /*repeats*/, BYTE scan_code, BOOL is_extended, BOOL /*is_with_alt*/,
                 BOOL was_down_before, BOOL is_up_now) {
    const bool pressed = !is_up_now;
    const bool repeat = pressed && was_down_before;

    // ---- Teclas rápidas: nunca se reenvían al compositor ----
    if (key == kVkF11) {
        g_f11.store(pressed, std::memory_order_release);
        return;
    }
    if (key == kVkF9 || key == kVkF10 || key == kVkF12) {
        if (pressed && !repeat) {
            uint32_t bit = 0;
            const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            if (key == kVkF9) {
                // Ctrl+F9/F10 son atajos globales de KWin (Present Windows): no llegan al juego.
                bit = shift ? kHotkeyClose : kHotkeyF9;
            } else if (key == kVkF12) {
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

uint32_t take_hotkeys() { return g_hotkeys.exchange(0, std::memory_order_acq_rel); }
bool f11_held() { return g_f11.load(std::memory_order_acquire); }
bool shift_held() { return (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0; }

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
