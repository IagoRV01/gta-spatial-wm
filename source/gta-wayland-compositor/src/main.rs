//! gta-wayland-compositor
//!
//! Compositor Wayland headless: expone `WAYLAND_DISPLAY=wayland-gta`, compone cada
//! ventana xdg_toplevel por CPU y la publica en `/dev/shm/gta_wayland_ipc`, de donde la
//! lee el plugin `SpatialWayland.asi` de GTA V para dibujarla como un plano 3D.
//! Es independiente del juego: si GTA se cierra, las aplicaciones siguen vivas.

mod apps;
mod icons;
mod panel;
mod tray;
mod input;
mod ipc;
mod wayland;

use std::error::Error;
use std::io::IsTerminal;
use std::sync::Arc;
use std::time::Duration;

use calloop::generic::Generic;
use calloop::signals::{Signal, Signals};
use calloop::timer::{TimeoutAction, Timer};
use calloop::{EventLoop, Interest, Mode, PostAction};
use smithay::reexports::wayland_server::Display;
use smithay::wayland::socket::ListeningSocketSource;
use tracing::{error, info, warn};
use tracing_subscriber::EnvFilter;

use crate::ipc::{IpcRegion, MAX_HEIGHT, MAX_WIDTH, SHM_PATH, TOTAL_SIZE};
use crate::wayland::{ClientState, GtaWm};

/// Periodo del tick de entrada/composición. 2 ms => latencia de entrada < 2 ms.
const TICK: Duration = Duration::from_millis(2);

#[derive(Clone, Debug)]
pub struct Config {
    pub socket_name: String,
    pub terminal: String,
    pub autostart: Vec<String>,
    pub xkb_layout: String,
    pub xkb_variant: String,
    pub xkb_options: Option<String>,
    pub repeat_delay_ms: i32,
    pub repeat_rate_hz: i32,
    pub refresh_hz: u32,
    pub default_width: i32,
    pub default_height: i32,
}

impl Config {
    fn from_env_and_args() -> Result<Self, String> {
        let env = |k: &str| std::env::var(k).ok().filter(|v| !v.is_empty());
        let mut cfg = Config {
            socket_name: env("GTA_WM_SOCKET").unwrap_or_else(|| "wayland-gta".to_string()),
            terminal: env("GTA_WM_TERMINAL").unwrap_or_else(|| "foot".to_string()),
            autostart: Vec::new(),
            xkb_layout: env("GTA_WM_XKB_LAYOUT").unwrap_or_default(),
            xkb_variant: env("GTA_WM_XKB_VARIANT").unwrap_or_default(),
            xkb_options: env("GTA_WM_XKB_OPTIONS"),
            repeat_delay_ms: 250,
            repeat_rate_hz: 30,
            refresh_hz: 60,
            default_width: 1280,
            default_height: 720,
        };

        let mut args = std::env::args().skip(1);
        while let Some(arg) = args.next() {
            let mut value = |name: &str| args.next().ok_or_else(|| format!("falta el valor de {name}"));
            match arg.as_str() {
                "--socket" => cfg.socket_name = value("--socket")?,
                "--terminal" => cfg.terminal = value("--terminal")?,
                "--spawn" => cfg.autostart.push(value("--spawn")?),
                "--xkb-layout" => cfg.xkb_layout = value("--xkb-layout")?,
                "--xkb-variant" => cfg.xkb_variant = value("--xkb-variant")?,
                "--xkb-options" => cfg.xkb_options = Some(value("--xkb-options")?),
                "--repeat-delay" => cfg.repeat_delay_ms = parse(&value("--repeat-delay")?, "--repeat-delay")?,
                "--repeat-rate" => cfg.repeat_rate_hz = parse(&value("--repeat-rate")?, "--repeat-rate")?,
                "--refresh" => cfg.refresh_hz = parse(&value("--refresh")?, "--refresh")?,
                "--size" => {
                    let v = value("--size")?;
                    let (w, h) = v.split_once('x').ok_or("--size espera ANCHOxALTO, p.ej. 1280x720")?;
                    cfg.default_width = parse(w, "--size")?;
                    cfg.default_height = parse(h, "--size")?;
                }
                "-h" | "--help" => {
                    print_help();
                    std::process::exit(0);
                }
                other => return Err(format!("argumento desconocido: {other} (usa --help)")),
            }
        }
        cfg.refresh_hz = cfg.refresh_hz.clamp(10, 240);
        cfg.default_width = cfg.default_width.clamp(64, MAX_WIDTH as i32);
        cfg.default_height = cfg.default_height.clamp(64, MAX_HEIGHT as i32);
        Ok(cfg)
    }
}

fn parse<T: std::str::FromStr>(s: &str, name: &str) -> Result<T, String> {
    s.trim().parse().map_err(|_| format!("valor inválido para {name}: {s}"))
}

fn print_help() {
    println!(
        "gta-wayland-compositor — ventanas Wayland dentro de GTA V\n\n\
         USO: gta-wayland-compositor [opciones]\n\n\
         --socket NOMBRE        socket Wayland (def. wayland-gta, env GTA_WM_SOCKET)\n\
         --terminal CMD         terminal para F10 (def. foot, env GTA_WM_TERMINAL)\n\
         --spawn CMD            lanza CMD al arrancar (repetible)\n\
         --xkb-layout L         distribución xkb, p.ej. es (env GTA_WM_XKB_LAYOUT)\n\
         --xkb-variant V        variante xkb (env GTA_WM_XKB_VARIANT)\n\
         --xkb-options O        opciones xkb (env GTA_WM_XKB_OPTIONS)\n\
         --repeat-delay MS      retardo de repetición (def. 250)\n\
         --repeat-rate HZ       tasa de repetición (def. 30)\n\
         --refresh HZ           frecuencia de composición y frame callbacks (def. 60)\n\
         --size WxH             tamaño inicial de ventana (def. 1280x720, máx. {MAX_WIDTH}x{MAX_HEIGHT})\n\n\
         Memoria compartida: {SHM_PATH} ({TOTAL_SIZE} bytes)"
    );
}

fn main() {
    tracing_subscriber::fmt()
        .with_env_filter(EnvFilter::try_from_default_env().unwrap_or_else(|_| EnvFilter::new("info")))
        // Sin códigos de color cuando la salida va a un archivo de log.
        .with_ansi(std::io::stderr().is_terminal())
        .with_writer(std::io::stderr)
        .init();

    if let Err(err) = run() {
        error!("error fatal: {err}");
        std::process::exit(1);
    }
}

fn run() -> Result<(), Box<dyn Error>> {
    let config = Config::from_env_and_args()?;
    if std::env::var_os("XDG_RUNTIME_DIR").is_none() {
        return Err("XDG_RUNTIME_DIR no está definido (necesario para el socket Wayland)".into());
    }

    let mut event_loop: EventLoop<'static, GtaWm> = EventLoop::try_new()?;
    let display: Display<GtaWm> = Display::new()?;
    let display_handle = display.handle();

    let ipc = IpcRegion::create().map_err(|e| format!("no se pudo crear {SHM_PATH}: {e}"))?;
    info!(path = SHM_PATH, bytes = TOTAL_SIZE, "memoria compartida inicializada");

    let socket = ListeningSocketSource::with_name(&config.socket_name)
        .map_err(|e| format!("no se pudo abrir el socket {}: {e}", config.socket_name))?;
    let autostart = config.autostart.clone();
    let socket_name = config.socket_name.clone();
    let mut state = GtaWm::new(&display_handle, ipc, config)?;

    let handle = event_loop.handle();

    handle.insert_source(socket, |stream, _, state| {
        if let Err(err) = state
            .display_handle
            .insert_client(stream, Arc::new(ClientState::default()))
        {
            warn!(%err, "no se pudo registrar el cliente");
        }
    })?;

    handle.insert_source(
        Generic::new(display, Interest::READ, Mode::Level),
        |_, display, state| {
            // SAFETY: no se suelta (drop) el Display dentro del callback.
            unsafe {
                display.get_mut().dispatch_clients(state)?;
            }
            Ok(PostAction::Continue)
        },
    )?;

    handle.insert_source(Timer::immediate(), |_, _, state| {
        state.tick();
        TimeoutAction::ToDuration(TICK)
    })?;

    // SIGTERM/SIGINT: salida limpia (se borra el socket al soltar ListeningSocketSource y,
    // después del bucle, el archivo de /dev/shm). El plugin remapea si el archivo cambia.
    let loop_signal = event_loop.get_signal();
    handle.insert_source(Signals::new(&[Signal::SIGTERM, Signal::SIGINT])?, move |event, _, _| {
        info!(signal = ?event.signal(), "señal recibida: cerrando");
        loop_signal.stop();
    })?;

    info!("escuchando en WAYLAND_DISPLAY={socket_name}");
    for cmd in &autostart {
        state.spawn_command(cmd);
    }

    event_loop.run(None, &mut state, |state| {
        if let Err(err) = state.display_handle.flush_clients() {
            warn!(%err, "flush de clientes fallido");
        }
    })?;
    drop(event_loop);
    drop(state);
    icons::remove_file();
    panel::remove_file();
    tray::remove_file();
    if let Err(err) = std::fs::remove_file(SHM_PATH) {
        warn!(%err, "no se pudo borrar {SHM_PATH}");
    }
    info!("compositor cerrado");
    Ok(())
}
