//! Traducción de los eventos que llegan de GTA V (cola SPSC en memoria compartida) a
//! eventos wl_pointer / wl_keyboard del seat Wayland.
//!
//! Teclado: el plugin envía el scancode PS/2 set 1 que entrega Windows/Wine (más el flag
//! "extended" y la virtual-key como respaldo). Aquí se convierte a keycode evdev de Linux
//! y smithay lo pasa por xkbcommon (keycode xkb = evdev + 8) con la distribución elegida.
//! Si el scancode es 0 (teclas inyectadas), se resuelve la VK con un keymap xkbcommon
//! propio: VK -> keysym -> keycode que produce ese keysym en el nivel 0.

use std::collections::{HashMap, HashSet};
use std::time::{Duration, Instant};

use smithay::backend::input::{Axis, AxisSource, ButtonState, KeyState};
use smithay::input::keyboard::{FilterResult, Keycode};
use smithay::input::pointer::{AxisFrame, ButtonEvent, MotionEvent};
use smithay::utils::{Logical, Point, SERIAL_COUNTER};
use tracing::{debug, info, warn};
use xkbcommon::xkb;

use crate::ipc::{
    IpcEvent, EV_CLOSE, EV_FOCUS, EV_KEY, EV_POINTER_AXIS, EV_POINTER_BUTTON, EV_POINTER_LEAVE, EV_POINTER_MOTION,
    EV_RESIZE, EV_SPAWN, EV_TRAY, KEY_EXTENDED_FLAG, KEY_SCANCODE_MASK, KEY_VK_SHIFT, MAX_SLOTS, NO_SLOT, SPAWN_APP, SPAWN_SWITCH_DESKTOP, SPAWN_TERMINAL,
};
use crate::wayland::GtaWm;
use crate::Config;

/// Tiempo sin latido de GTA tras el cual se considera que el juego se ha cerrado.
const CLIENT_TIMEOUT: Duration = Duration::from_millis(1500);
/// Máximo de eventos procesados por tick (evita monopolizar el bucle si la cola se llena).
const MAX_EVENTS_PER_TICK: usize = 2048;

const BTN_LEFT: u32 = 0x110;
const BTN_TASK: u32 = 0x117;

pub struct InputState {
    pressed_keys: HashSet<u32>,
    pressed_buttons: HashSet<u32>,
    pub pointer_slot: Option<usize>,
    last_client_heartbeat: u64,
    last_heartbeat_change: Instant,
    client_attached: bool,
    vk_keysym_to_evdev: HashMap<u32, u32>,
}

impl InputState {
    pub fn new(config: &Config) -> Self {
        InputState {
            pressed_keys: HashSet::new(),
            pressed_buttons: HashSet::new(),
            pointer_slot: None,
            last_client_heartbeat: 0,
            last_heartbeat_change: Instant::now(),
            client_attached: false,
            vk_keysym_to_evdev: build_keysym_table(config),
        }
    }
}

/// Construye keysym -> evdev con xkbcommon para la distribución configurada.
fn build_keysym_table(config: &Config) -> HashMap<u32, u32> {
    let mut table = HashMap::new();
    let context = xkb::Context::new(xkb::CONTEXT_NO_FLAGS);
    let Some(keymap) = xkb::Keymap::new_from_names(
        &context,
        "",
        "",
        config.xkb_layout.as_str(),
        config.xkb_variant.as_str(),
        config.xkb_options.clone(),
        xkb::KEYMAP_COMPILE_NO_FLAGS,
    ) else {
        warn!("xkbcommon no pudo compilar el keymap; el respaldo por VK usará posiciones US");
        return table;
    };
    keymap.key_for_each(|km, keycode| {
        let raw = keycode.raw();
        if raw < 8 {
            return;
        }
        for sym in km.key_get_syms_by_level(keycode, 0, 0) {
            // Se queda con el keycode más bajo para cada keysym (teclas principales).
            table.entry(sym.raw()).or_insert(raw - 8);
        }
    });
    debug!(entries = table.len(), "tabla keysym->evdev construida");
    table
}

/// Detecta arranque/cierre de GTA por su latido. Al desaparecer se sueltan todas las
/// teclas y botones para no dejar aplicaciones con teclas "pegadas".
pub fn check_client_liveness(state: &mut GtaWm) {
    let heartbeat = state.ipc.client_heartbeat();
    if heartbeat != state.input.last_client_heartbeat {
        state.input.last_client_heartbeat = heartbeat;
        state.input.last_heartbeat_change = Instant::now();
        if !state.input.client_attached && heartbeat != 0 {
            state.input.client_attached = true;
            state.ipc.set_client_attached(true);
            info!("GTA V conectado a la memoria compartida");
            // El plugin descarta lo que hubiera en los buffers al (re)conectarse: se vuelve a
            // publicar cada ventana para que aparezcan aunque estén quietas.
            for slot in state.slots.iter_mut().flatten() {
                slot.dirty = true;
            }
        }
    } else if state.input.client_attached && state.input.last_heartbeat_change.elapsed() > CLIENT_TIMEOUT {
        state.input.client_attached = false;
        state.ipc.set_client_attached(false);
        info!("GTA V desconectado: se liberan entradas, las aplicaciones siguen vivas");
        release_all(state);
        pointer_leave(state);
        state.set_keyboard_focus(None);
    }
}

pub fn process_events(state: &mut GtaWm) {
    for _ in 0..MAX_EVENTS_PER_TICK {
        let Some(event) = state.ipc.pop_event() else {
            break;
        };
        dispatch(state, event);
    }
}

fn valid_slot(state: &GtaWm, slot: u32) -> Option<usize> {
    let slot = slot as usize;
    (slot < MAX_SLOTS && state.slots[slot].is_some()).then_some(slot)
}

fn dispatch(state: &mut GtaWm, event: IpcEvent) {
    match event.kind {
        EV_POINTER_MOTION => {
            if let Some(slot) = valid_slot(state, event.slot) {
                pointer_motion(state, slot, event.x, event.y);
            }
        }
        EV_POINTER_BUTTON => {
            if let Some(slot) = valid_slot(state, event.slot) {
                pointer_button(state, slot, event.code, event.value != 0);
            }
        }
        EV_POINTER_AXIS => {
            if valid_slot(state, event.slot).is_some() {
                pointer_axis(state, event.code, event.delta);
            }
        }
        EV_KEY => {
            if let Some(slot) = valid_slot(state, event.slot) {
                key(state, slot, event.code, event.value != 0);
            }
        }
        EV_FOCUS => {
            if event.slot == NO_SLOT {
                release_all(state);
                state.set_keyboard_focus(None);
            } else if let Some(slot) = valid_slot(state, event.slot) {
                if state.focused_slot != Some(slot) {
                    release_keys(state);
                    state.set_keyboard_focus(Some(slot));
                }
            }
        }
        EV_SPAWN => {
            if event.code == SPAWN_TERMINAL {
                state.spawn_terminal();
            } else if event.code == SPAWN_APP {
                state.spawn_app(event.value, event.slot);
            } else if event.code == SPAWN_SWITCH_DESKTOP {
                state.switch_to_desktop();
            }
        }
        EV_TRAY => {
            let _ = state.tray.send(event.code);
        }
        EV_CLOSE => {
            if let Some(slot) = valid_slot(state, event.slot) {
                state.close_slot(slot);
            }
        }
        EV_RESIZE => {
            if let Some(slot) = valid_slot(state, event.slot) {
                state.resize_slot(slot, event.code as i32, event.value);
            }
        }
        EV_POINTER_LEAVE => pointer_leave(state),
        other => debug!(kind = other, "evento IPC desconocido ignorado"),
    }
}

fn pointer_motion(state: &mut GtaWm, slot: usize, u: f32, v: f32) {
    let Some(rect) = state.slot_canvas_rect(slot) else {
        return;
    };
    let u = if u.is_finite() { u.clamp(0.0, 1.0) } else { 0.0 } as f64;
    let v = if v.is_finite() { v.clamp(0.0, 1.0) } else { 0.0 } as f64;
    // Centro del píxel, nunca fuera del último píxel.
    let cx = (u * rect.size.w as f64).min(rect.size.w as f64 - 0.5);
    let cy = (v * rect.size.h as f64).min(rect.size.h as f64 - 0.5);
    let location: Point<f64, Logical> = Point::from((cx, cy)) + rect.loc.to_f64();

    let focus = state.surface_under(slot, location).map(|(s, loc)| (s, loc.to_f64()));
    let serial = SERIAL_COUNTER.next_serial();
    let time = state.now_ms();
    let pointer = state.pointer.clone();
    pointer.motion(state, focus, &MotionEvent { location, serial, time });
    pointer.frame(state);
    state.input.pointer_slot = Some(slot);
}

pub fn pointer_leave(state: &mut GtaWm) {
    if state.input.pointer_slot.take().is_none() {
        return;
    }
    let serial = SERIAL_COUNTER.next_serial();
    let time = state.now_ms();
    let pointer = state.pointer.clone();
    pointer.motion(
        state,
        None,
        &MotionEvent {
            location: (-1.0, -1.0).into(),
            serial,
            time,
        },
    );
    pointer.frame(state);
}

fn pointer_button(state: &mut GtaWm, slot: usize, code: u32, pressed: bool) {
    if !(BTN_LEFT..=BTN_TASK).contains(&code) {
        return;
    }
    if pressed {
        if !state.input.pressed_buttons.insert(code) {
            return;
        }
        // Click-to-focus + cierre de menús al pulsar fuera.
        if state.focused_slot != Some(slot) {
            release_keys(state);
            state.set_keyboard_focus(Some(slot));
        }
        let under_popup = state
            .pointer
            .current_focus()
            .is_some_and(|surface| state.is_popup_surface(&surface));
        if !under_popup {
            state.dismiss_grabbed_popups(slot);
        }
    } else if !state.input.pressed_buttons.remove(&code) {
        return;
    }
    let serial = SERIAL_COUNTER.next_serial();
    let time = state.now_ms();
    let pointer = state.pointer.clone();
    pointer.button(
        state,
        &ButtonEvent {
            serial,
            time,
            button: code,
            state: if pressed { ButtonState::Pressed } else { ButtonState::Released },
        },
    );
    pointer.frame(state);
}

fn pointer_axis(state: &mut GtaWm, code: u32, steps: f32) {
    if !steps.is_finite() || steps == 0.0 {
        return;
    }
    let axis = if code == 1 { Axis::Horizontal } else { Axis::Vertical };
    let time = state.now_ms();
    let steps = steps.clamp(-50.0, 50.0) as f64;
    let frame = AxisFrame::new(time)
        .source(AxisSource::Wheel)
        .value(axis, steps * 15.0)
        .v120(axis, (steps * 120.0).round() as i32);
    let pointer = state.pointer.clone();
    pointer.axis(state, frame);
    pointer.frame(state);
}

fn key(state: &mut GtaWm, slot: usize, code: u32, pressed: bool) {
    let scancode = code & KEY_SCANCODE_MASK;
    let extended = code & KEY_EXTENDED_FLAG != 0;
    let vk = (code >> KEY_VK_SHIFT) & 0xFF;
    let Some(evdev) = scancode_to_evdev(scancode, extended, vk).or_else(|| vk_to_evdev(&state.input, vk)) else {
        debug!(scancode, extended, vk, "tecla sin mapeo");
        return;
    };

    if pressed {
        // La repetición la hace el cliente con repeat_info; ignoramos auto-repeat de Windows.
        if !state.input.pressed_keys.insert(evdev) {
            return;
        }
    } else if !state.input.pressed_keys.remove(&evdev) {
        return;
    }

    if state.focused_slot != Some(slot) {
        state.set_keyboard_focus(Some(slot));
    }
    send_key(state, evdev, pressed);
}

fn send_key(state: &mut GtaWm, evdev: u32, pressed: bool) {
    let serial = SERIAL_COUNTER.next_serial();
    let time = state.now_ms();
    let keyboard = state.keyboard.clone();
    keyboard.input::<(), _>(
        state,
        Keycode::new(evdev + 8),
        if pressed { KeyState::Pressed } else { KeyState::Released },
        serial,
        time,
        |_, _, _| FilterResult::Forward,
    );
}

fn release_keys(state: &mut GtaWm) {
    let keys: Vec<u32> = state.input.pressed_keys.drain().collect();
    for evdev in keys {
        send_key(state, evdev, false);
    }
}

fn release_all(state: &mut GtaWm) {
    release_keys(state);
    let buttons: Vec<u32> = state.input.pressed_buttons.drain().collect();
    let pointer = state.pointer.clone();
    for button in buttons {
        let serial = SERIAL_COUNTER.next_serial();
        let time = state.now_ms();
        pointer.button(
            state,
            &ButtonEvent {
                serial,
                time,
                button,
                state: ButtonState::Released,
            },
        );
    }
    pointer.frame(state);
}

// ---------------------------------------------------------------------------------------
// Tablas de mapeo
// ---------------------------------------------------------------------------------------

/// Scancode PS/2 set 1 (lo que entrega Windows/Wine en lParam) -> keycode evdev.
/// En set 1 sin prefijo E0 los códigos 0x01..=0x53 coinciden con evdev (KEY_ESC=1 ...
/// KEY_KPDOT=83), que es exactamente como el kernel define la tabla atkbd.
pub fn scancode_to_evdev(scancode: u32, extended: bool, vk: u32) -> Option<u32> {
    if scancode == 0 {
        return None;
    }
    if !extended {
        return match scancode {
            // Pausa llega como 0x45 SIN extended (NumLock llega CON extended en Windows).
            0x45 if vk == 0x13 => Some(119), // KEY_PAUSE
            0x45 => Some(69),                // KEY_NUMLOCK
            0x01..=0x53 => Some(scancode),
            0x54 => Some(99),  // Alt+ImprPant -> KEY_SYSRQ
            0x56 => Some(86),  // KEY_102ND (tecla <> de teclados ISO / españoles)
            0x57 => Some(87),  // KEY_F11
            0x58 => Some(88),  // KEY_F12
            0x64 => Some(183), // KEY_F13
            0x65 => Some(184),
            0x66 => Some(185),
            0x67 => Some(186),
            0x68 => Some(187),
            0x69 => Some(188),
            0x6A => Some(189),
            0x6B => Some(190),
            0x6C => Some(191),
            0x6D => Some(192),
            0x6E => Some(193),
            0x76 => Some(194), // KEY_F24
            0x70 => Some(93),  // KEY_KATAKANAHIRAGANA
            0x73 => Some(89),  // KEY_RO
            0x79 => Some(92),  // KEY_HENKAN
            0x7B => Some(94),  // KEY_MUHENKAN
            0x7D => Some(124), // KEY_YEN
            0x7E => Some(121), // KEY_KPCOMMA
            _ => None,
        };
    }
    match scancode {
        0x1C => Some(96),  // KEY_KPENTER
        0x1D => Some(97),  // KEY_RIGHTCTRL
        0x35 => Some(98),  // KEY_KPSLASH
        0x37 => Some(99),  // KEY_SYSRQ (ImprPant)
        0x38 => Some(100), // KEY_RIGHTALT (AltGr)
        0x45 => Some(69),  // KEY_NUMLOCK
        0x46 => Some(119), // Ctrl+Pausa -> KEY_PAUSE
        0x47 => Some(102), // KEY_HOME
        0x48 => Some(103), // KEY_UP
        0x49 => Some(104), // KEY_PAGEUP
        0x4B => Some(105), // KEY_LEFT
        0x4D => Some(106), // KEY_RIGHT
        0x4F => Some(107), // KEY_END
        0x50 => Some(108), // KEY_DOWN
        0x51 => Some(109), // KEY_PAGEDOWN
        0x52 => Some(110), // KEY_INSERT
        0x53 => Some(111), // KEY_DELETE
        0x5B => Some(125), // KEY_LEFTMETA
        0x5C => Some(126), // KEY_RIGHTMETA
        0x5D => Some(127), // KEY_COMPOSE (tecla menú)
        0x5E => Some(116), // KEY_POWER
        0x5F => Some(142), // KEY_SLEEP
        0x63 => Some(143), // KEY_WAKEUP
        0x10 => Some(165), // KEY_PREVIOUSSONG
        0x19 => Some(163), // KEY_NEXTSONG
        0x20 => Some(113), // KEY_MUTE
        0x22 => Some(164), // KEY_PLAYPAUSE
        0x24 => Some(166), // KEY_STOPCD
        0x2E => Some(114), // KEY_VOLUMEDOWN
        0x30 => Some(115), // KEY_VOLUMEUP
        0x32 => Some(172), // KEY_HOMEPAGE
        0x6A => Some(158), // KEY_BACK
        0x69 => Some(159), // KEY_FORWARD
        0x65 => Some(217), // KEY_SEARCH
        _ => None,
    }
}

/// Respaldo cuando no hay scancode: virtual-key de Windows -> evdev.
fn vk_to_evdev(input: &InputState, vk: u32) -> Option<u32> {
    // Teclas no imprimibles: independientes de la distribución.
    let fixed = match vk {
        0x08 => Some(14),  // VK_BACK
        0x09 => Some(15),  // VK_TAB
        0x0D => Some(28),  // VK_RETURN
        0x10 => Some(42),  // VK_SHIFT
        0x11 => Some(29),  // VK_CONTROL
        0x12 => Some(56),  // VK_MENU
        0x13 => Some(119), // VK_PAUSE
        0x14 => Some(58),  // VK_CAPITAL
        0x1B => Some(1),   // VK_ESCAPE
        0x20 => Some(57),  // VK_SPACE
        0x21 => Some(104), // VK_PRIOR
        0x22 => Some(109), // VK_NEXT
        0x23 => Some(107), // VK_END
        0x24 => Some(102), // VK_HOME
        0x25 => Some(105), // VK_LEFT
        0x26 => Some(103), // VK_UP
        0x27 => Some(106), // VK_RIGHT
        0x28 => Some(108), // VK_DOWN
        0x2C => Some(99),  // VK_SNAPSHOT
        0x2D => Some(110), // VK_INSERT
        0x2E => Some(111), // VK_DELETE
        0x5B => Some(125), // VK_LWIN
        0x5C => Some(126), // VK_RWIN
        0x5D => Some(127), // VK_APPS
        0x60 => Some(82),  // VK_NUMPAD0
        0x61 => Some(79),
        0x62 => Some(80),
        0x63 => Some(81),
        0x64 => Some(75),
        0x65 => Some(76),
        0x66 => Some(77),
        0x67 => Some(71),
        0x68 => Some(72),
        0x69 => Some(73), // VK_NUMPAD9
        0x6A => Some(55), // VK_MULTIPLY
        0x6B => Some(78), // VK_ADD
        0x6D => Some(74), // VK_SUBTRACT
        0x6E => Some(83), // VK_DECIMAL
        0x6F => Some(98), // VK_DIVIDE
        0x70..=0x79 => Some(59 + (vk - 0x70)), // F1..F10
        0x7A => Some(87),                       // F11
        0x7B => Some(88),                       // F12
        0x90 => Some(69),                       // VK_NUMLOCK
        0x91 => Some(70),                       // VK_SCROLL
        0xA0 => Some(42),                       // VK_LSHIFT
        0xA1 => Some(54),                       // VK_RSHIFT
        0xA2 => Some(29),                       // VK_LCONTROL
        0xA3 => Some(97),                       // VK_RCONTROL
        0xA4 => Some(56),                       // VK_LMENU
        0xA5 => Some(100),                      // VK_RMENU
        _ => None,
    };
    if fixed.is_some() {
        return fixed;
    }

    // Letras y dígitos: VK = carácter ASCII en mayúscula -> keysym latino en minúscula,
    // resuelto con el keymap xkbcommon de la distribución activa.
    let keysym = match vk {
        0x30..=0x39 => Some(vk),        // XK_0..XK_9
        0x41..=0x5A => Some(vk + 0x20), // XK_a..XK_z
        _ => None,
    };
    if let Some(sym) = keysym {
        if let Some(&evdev) = input.vk_keysym_to_evdev.get(&sym) {
            return Some(evdev);
        }
    }

    // Último recurso: posiciones físicas de un teclado US.
    us_position_fallback(vk)
}

fn us_position_fallback(vk: u32) -> Option<u32> {
    const LETTERS: [u32; 26] = [
        30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50, 49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44,
    ];
    match vk {
        0x30 => Some(11),
        0x31..=0x39 => Some(2 + (vk - 0x31)),
        0x41..=0x5A => Some(LETTERS[(vk - 0x41) as usize]),
        0xBA => Some(39), // VK_OEM_1
        0xBB => Some(13), // VK_OEM_PLUS
        0xBC => Some(51), // VK_OEM_COMMA
        0xBD => Some(12), // VK_OEM_MINUS
        0xBE => Some(52), // VK_OEM_PERIOD
        0xBF => Some(53), // VK_OEM_2
        0xC0 => Some(41), // VK_OEM_3
        0xDB => Some(26), // VK_OEM_4
        0xDC => Some(43), // VK_OEM_5
        0xDD => Some(27), // VK_OEM_6
        0xDE => Some(40), // VK_OEM_7
        0xE2 => Some(86), // VK_OEM_102
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn scancodes_basicos() {
        assert_eq!(scancode_to_evdev(0x01, false, 0x1B), Some(1)); // Esc
        assert_eq!(scancode_to_evdev(0x1E, false, 0x41), Some(30)); // A
        assert_eq!(scancode_to_evdev(0x1C, true, 0x0D), Some(96)); // Enter numérico
        assert_eq!(scancode_to_evdev(0x48, true, 0x26), Some(103)); // Flecha arriba
        assert_eq!(scancode_to_evdev(0x45, false, 0x13), Some(119)); // Pausa
        assert_eq!(scancode_to_evdev(0x45, true, 0x90), Some(69)); // NumLock
        assert_eq!(scancode_to_evdev(0x56, false, 0xE2), Some(86)); // <> ISO
        assert_eq!(scancode_to_evdev(0, false, 0x41), None);
    }

    #[test]
    fn respaldo_us() {
        assert_eq!(us_position_fallback(0x41), Some(30));
        assert_eq!(us_position_fallback(0x5A), Some(44));
        assert_eq!(us_position_fallback(0x30), Some(11));
    }
}
