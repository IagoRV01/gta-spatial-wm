// input_bridge.h — teclado (callback de ScriptHookV, hilo de ventana) y ratón (hilo de
// script) hacia la cola de eventos del compositor.
#pragma once

#include <windows.h>

#include <cstdint>

namespace input_bridge {

// Teclas rápidas detectadas en el hilo de ventana, consumidas por el hilo de script.
enum Hotkey : uint32_t {
    kHotkeyF9 = 1u << 0,         // modo escritorio / modo juego
    kHotkeyF10 = 1u << 1,        // invocar ventana activa (o abrir terminal)
    kHotkeyF10Shift = 1u << 2,   // abrir terminal nueva
    kHotkeyClose = 1u << 3,      // Shift+F9: cerrar ventana apuntada (Ctrl+F10 lo reserva KWin)
    kHotkeyF12 = 1u << 4,        // anclar / desanclar al vehículo o jugador
    kHotkeyStart = 1u << 5,      // menú Inicio de la barra de tareas
};

void on_keyboard(DWORD key, WORD repeats, BYTE scan_code, BOOL is_extended, BOOL is_with_alt,
                 BOOL was_down_before, BOOL is_up_now);

// Subclase de la ventana del juego (por delante de la de ScriptHookV): en modo escritorio se
// queda los mensajes de teclado para que los callbacks de teclado de otros mods (Menyoo,
// trainers...) no reaccionen a lo que se escribe en las ventanas. Llamar desde el hilo de
// script cuando ScriptHookV ya ha enganchado la ventana.
void install_keyboard_capture();
void remove_keyboard_capture();

// Movimiento relativo del ratón acumulado desde la última llamada, leído de WM_INPUT (raw
// input) en la subclase de la ventana: 1:1 en píxeles y sin el límite por frame de los
// controles de GTA. Devuelve false si todavía no ha llegado ningún WM_INPUT de ratón.
bool take_raw_mouse(int& dx, int& dy);
// Botones (máscara como poll_mouse_buttons) pulsados desde la última llamada según WM_INPUT:
// detecta clics tan rápidos que pulsan y sueltan entre dos sondeos.
uint32_t take_raw_presses();

// Captura de texto (buscador del menú Inicio): mientras está activa, los caracteres (WM_CHAR,
// incluidos 0x08 retroceso, 0x0D Intro y 0x1B Esc) y las flechas (kTextUp/kTextDown) se
// guardan aquí en vez de ir a una ventana.
constexpr wchar_t kTextUp = 0xE000;
constexpr wchar_t kTextDown = 0xE001;
constexpr wchar_t kTextLeft = 0xE002;
constexpr wchar_t kTextRight = 0xE003;
void set_text_capture(bool on);
// Copia hasta `cap` caracteres pendientes; devuelve cuántos.
int take_text(wchar_t* out, int cap);

uint32_t take_hotkeys();
bool f11_held();
bool shift_held();
bool alt_held();

// Destino de teclado del escritorio plano sin ventana con foco: se captura (no llega a GTA ni
// a otros mods) pero no se reenvía a ninguna ventana.
constexpr uint32_t kKeySink = 0xFFFFFFFEu;

// Slot que recibe el teclado (gtwl::kNoSlot = modo juego, nada se reenvía; kKeySink = se traga).
void set_key_target(uint32_t slot);
uint32_t key_target();

// Emite un Ctrl izquierdo retenido si no llegó AltGr a tiempo (hilo de script).
void flush_pending(uint64_t now_ms);

// Estado de botones del ratón (VK_LBUTTON…) como máscara de bits: bit i = botón i.
uint32_t poll_mouse_buttons();
uint32_t mouse_button_code(int index);  // índice -> BTN_* de Linux
constexpr int kMouseButtonCount = 5;

}  // namespace input_bridge
