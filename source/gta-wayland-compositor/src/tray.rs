//! Bandeja del sistema de la barra de tareas de GTA: estado real del escritorio (volumen de
//! PipeWire, red de NetworkManager, Bluetooth, distribución de teclado) y sus acciones.
//!
//! Un hilo consulta el estado cada 2 s (y justo después de cada acción) y lo escribe en
//! /dev/shm/gta_wayland_tray (clave=valor) para el plugin:
//!   volume=<0-150>  muted=0|1  net=none|wired|wifi  net_name=<conexión>  wifi_signal=<0-100>
//!   bt_present=0|1  bt_on=0|1  layout=<es>

use std::fs;
use std::process::{Command, Stdio};
use std::sync::mpsc::{self, Receiver, RecvTimeoutError, Sender};
use std::time::Duration;

use tracing::{info, warn};

pub const TRAY_PATH: &str = "/dev/shm/gta_wayland_tray";

// Acciones (IpcEvent::code de EV_TRAY)
pub const TRAY_VOLUME_UP: u32 = 1;
pub const TRAY_VOLUME_DOWN: u32 = 2;
pub const TRAY_MUTE: u32 = 3;
pub const TRAY_BLUETOOTH: u32 = 4;

fn run(cmd: &str, args: &[&str]) -> Option<String> {
    let out = Command::new(cmd).args(args).stdin(Stdio::null()).stderr(Stdio::null()).output().ok()?;
    out.status.success().then(|| String::from_utf8_lossy(&out.stdout).into_owned())
}

fn keyboard_layout() -> String {
    if let Ok(l) = std::env::var("GTA_WM_XKB_LAYOUT") {
        if !l.is_empty() {
            return l.split(',').next().unwrap_or("es").to_string();
        }
    }
    let home = std::env::var("HOME").unwrap_or_default();
    fs::read_to_string(format!("{home}/.config/kxkbrc"))
        .ok()
        .and_then(|t| t.lines().find_map(|l| l.strip_prefix("LayoutList=").map(|v| v.split(',').next().unwrap_or("").to_string())))
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| "es".to_string())
}

fn poll() -> String {
    // Volumen: "Volume: 0.45 [MUTED]"
    let (mut volume, mut muted) = (-1i32, false);
    if let Some(v) = run("wpctl", &["get-volume", "@DEFAULT_AUDIO_SINK@"]) {
        if let Some(num) = v.split_whitespace().nth(1).and_then(|n| n.parse::<f32>().ok()) {
            volume = (num * 100.0).round() as i32;
        }
        muted = v.contains("MUTED");
    }
    // Red: la primera conexión activa (cable antes que Wi-Fi).
    let (mut net, mut net_name, mut signal) = ("none", String::new(), 0);
    if let Some(dev) = run("nmcli", &["-t", "-f", "TYPE,STATE,CONNECTION", "device"]) {
        for line in dev.lines() {
            let f: Vec<&str> = line.splitn(3, ':').collect();
            if f.len() == 3 && f[1] == "connected" {
                if f[0] == "ethernet" {
                    net = "wired";
                    net_name = f[2].to_string();
                    break;
                }
                if f[0] == "wifi" && net == "none" {
                    net = "wifi";
                    net_name = f[2].to_string();
                }
            }
        }
        if net == "wifi" {
            if let Some(w) = run("nmcli", &["-t", "-f", "ACTIVE,SIGNAL", "device", "wifi"]) {
                signal = w.lines().find_map(|l| l.strip_prefix("yes:").and_then(|s| s.parse().ok())).unwrap_or(0);
            }
        }
    }
    // Bluetooth
    let (mut bt_present, mut bt_on) = (false, false);
    if let Some(s) = run("bluetoothctl", &["show"]) {
        bt_present = s.contains("Controller");
        bt_on = s.lines().any(|l| l.trim() == "Powered: yes");
    }
    format!(
        "volume={volume}\nmuted={}\nnet={net}\nnet_name={}\nwifi_signal={signal}\nbt_present={}\nbt_on={}\nlayout={}\n",
        muted as u8,
        net_name.replace('\n', " "),
        bt_present as u8,
        bt_on as u8,
        keyboard_layout(),
    )
}

fn act(code: u32) {
    let sink = "@DEFAULT_AUDIO_SINK@";
    match code {
        TRAY_VOLUME_UP => {
            let _ = run("wpctl", &["set-volume", "-l", "1.0", sink, "5%+"]);
        }
        TRAY_VOLUME_DOWN => {
            let _ = run("wpctl", &["set-volume", sink, "5%-"]);
        }
        TRAY_MUTE => {
            let _ = run("wpctl", &["set-mute", sink, "toggle"]);
        }
        TRAY_BLUETOOTH => {
            let on = run("bluetoothctl", &["show"]).is_some_and(|s| s.lines().any(|l| l.trim() == "Powered: yes"));
            let _ = run("bluetoothctl", &["power", if on { "off" } else { "on" }]);
        }
        _ => {}
    }
}

fn write(text: &str) {
    let tmp = format!("{TRAY_PATH}.tmp");
    if let Err(err) = fs::write(&tmp, text).and_then(|_| fs::rename(&tmp, TRAY_PATH)) {
        warn!(%err, "no se pudo escribir la bandeja");
    }
}

/// Arranca el hilo de la bandeja; devuelve el canal para pedirle acciones.
pub fn start() -> Sender<u32> {
    let (tx, rx): (Sender<u32>, Receiver<u32>) = mpsc::channel();
    std::thread::Builder::new()
        .name("bandeja".into())
        .spawn(move || {
            info!("bandeja del sistema en marcha");
            let mut last = String::new();
            loop {
                let state = poll();
                if state != last {
                    write(&state);
                    last = state;
                }
                match rx.recv_timeout(Duration::from_secs(2)) {
                    Ok(code) => act(code),
                    Err(RecvTimeoutError::Timeout) => {}
                    Err(RecvTimeoutError::Disconnected) => break,
                }
            }
        })
        .ok();
    tx
}

pub fn remove_file() {
    let _ = fs::remove_file(TRAY_PATH);
}
