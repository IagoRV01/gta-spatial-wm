//! Estado del compositor y protocolos Wayland: wl_compositor, wl_subcompositor, wl_shm,
//! xdg_shell, wl_seat, wl_data_device_manager y wl_output (+ xdg-output).
//!
//! Cada toplevel xdg ocupa uno de los 8 slots de la memoria compartida. En cada tick de
//! composición el árbol de superficies del toplevel (subsuperficies + popups xdg) se
//! compone por CPU en el buffer trasero del slot, recortado a la geometría de ventana
//! (sin sombras CSD), y se publica con el triple buffer.

use std::cell::RefCell;
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

use smithay::input::keyboard::{KeyboardHandle, XkbConfig};
use smithay::input::pointer::{CursorImageStatus, PointerHandle};
use smithay::input::{Seat, SeatHandler, SeatState};
use smithay::output::{Mode as OutputMode, Output, PhysicalProperties, Scale, Subpixel};
use smithay::reexports::wayland_protocols::xdg::shell::server::xdg_toplevel;
use smithay::reexports::wayland_server::backend::{ClientData, ClientId, DisconnectReason};
use smithay::reexports::wayland_server::protocol::wl_buffer::WlBuffer;
use smithay::reexports::wayland_server::protocol::wl_output::WlOutput;
use smithay::reexports::wayland_server::protocol::wl_seat::WlSeat;
use smithay::reexports::wayland_server::protocol::wl_shm;
use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::reexports::wayland_server::{Client, DisplayHandle, Resource};
use smithay::utils::{Logical, Point, Rectangle, Serial, Size, Transform, SERIAL_COUNTER};
use smithay::wayland::buffer::BufferHandler;
use smithay::wayland::compositor::{
    get_parent, with_states, with_surface_tree_downward, with_surface_tree_upward, BufferAssignment,
    CompositorClientState, CompositorHandler, CompositorState, SubsurfaceCachedState, SurfaceAttributes,
    SurfaceData, TraversalAction,
};
use smithay::wayland::output::{OutputHandler, OutputManagerState};
use smithay::wayland::selection::data_device::{
    set_data_device_focus, ClientDndGrabHandler, DataDeviceHandler, DataDeviceState, ServerDndGrabHandler,
};
use smithay::wayland::selection::SelectionHandler;
use smithay::wayland::shell::xdg::{
    PopupSurface, PositionerState, SurfaceCachedState, ToplevelSurface, XdgPopupSurfaceData, XdgShellHandler,
    XdgShellState, XdgToplevelSurfaceData,
};
use smithay::wayland::shm::{with_buffer_contents, ShmHandler, ShmState};
use smithay::{
    delegate_compositor, delegate_data_device, delegate_output, delegate_seat, delegate_shm, delegate_xdg_shell,
};
use tracing::{debug, info, warn};

use crate::input::InputState;
use crate::ipc::{IpcRegion, MAX_HEIGHT, MAX_SLOTS, MAX_WIDTH, SLOT_FLAG_MAXIMIZED, SLOT_MAPPED, SLOT_PENDING};
use crate::Config;

/// Datos por cliente exigidos por wayland-server.
#[derive(Default)]
pub struct ClientState {
    pub compositor_state: CompositorClientState,
}

impl ClientData for ClientState {
    fn initialized(&self, client_id: ClientId) {
        debug!(?client_id, "cliente conectado");
    }
    fn disconnected(&self, client_id: ClientId, reason: DisconnectReason) {
        debug!(?client_id, ?reason, "cliente desconectado");
    }
}

/// Copia privada (CPU) del último buffer wl_shm confirmado de una superficie.
/// El wl_buffer se libera inmediatamente tras copiarlo, así el cliente nunca se bloquea.
#[derive(Default)]
pub struct SurfaceBuffer {
    pub pixels: Vec<u8>,
    pub width: i32,
    pub height: i32,
    pub opaque: bool,
    pub mapped: bool,
}

pub struct WindowSlot {
    pub toplevel: ToplevelSurface,
    pub dirty: bool,
    pub mapped: bool,
    pub title: String,
    pub app_id: String,
    pub maximized: bool,
    pub canvas: Size<i32, Logical>,
}

pub struct GtaWm {
    pub display_handle: DisplayHandle,
    pub config: Config,
    pub start: Instant,

    pub compositor_state: CompositorState,
    pub xdg_shell_state: XdgShellState,
    pub shm_state: ShmState,
    /// Se conserva para mantener vivos los globals wl_output/xdg-output.
    #[allow(dead_code)]
    pub output_manager_state: OutputManagerState,
    pub seat_state: SeatState<GtaWm>,
    pub data_device_state: DataDeviceState,

    /// El seat debe vivir tanto como el compositor (global wl_seat).
    #[allow(dead_code)]
    pub seat: Seat<GtaWm>,
    pub keyboard: KeyboardHandle<GtaWm>,
    pub pointer: PointerHandle<GtaWm>,
    pub output: Output,

    pub slots: [Option<WindowSlot>; MAX_SLOTS],
    /// Toplevels que no caben en los 8 slots; reciben slot cuando se libera uno.
    pub waiting: Vec<ToplevelSurface>,
    pub popups: Vec<PopupSurface>,
    pub grabbed_popups: Vec<WlSurface>,
    pub frame_pending: Vec<WlSurface>,

    pub ipc: IpcRegion,
    pub input: InputState,
    pub focused_slot: Option<usize>,

    pub last_composite: Instant,
    /// Catálogo de aplicaciones publicado en el IPC (menú Inicio de GTA).
    pub apps: Vec<crate::apps::AppEntry>,
    pub apps_generation: u32,
    pub apps_scanned: Option<Instant>,
    /// Hilo de la bandeja del sistema (estado y acciones de volumen, Bluetooth...).
    pub tray: std::sync::mpsc::Sender<u32>,
    pub frame_interval: Duration,
}

impl GtaWm {
    pub fn new(dh: &DisplayHandle, ipc: IpcRegion, config: Config) -> Result<Self, Box<dyn std::error::Error>> {
        let compositor_state = CompositorState::new::<Self>(dh);
        let xdg_shell_state = XdgShellState::new::<Self>(dh);
        let shm_state = ShmState::new::<Self>(dh, Vec::new());
        let output_manager_state = OutputManagerState::new_with_xdg_output::<Self>(dh);
        let mut seat_state = SeatState::new();
        let data_device_state = DataDeviceState::new::<Self>(dh);

        let mut seat = seat_state.new_wl_seat(dh, "gta-seat");
        let keyboard = seat.add_keyboard(
            XkbConfig {
                rules: "",
                model: "",
                layout: &config.xkb_layout,
                variant: &config.xkb_variant,
                options: config.xkb_options.clone(),
            },
            config.repeat_delay_ms,
            config.repeat_rate_hz,
        )?;
        let pointer = seat.add_pointer();

        let output = Output::new(
            "GTA-SPATIAL-1".to_string(),
            PhysicalProperties {
                size: (527, 296).into(),
                subpixel: Subpixel::Unknown,
                make: "GTA Spatial WM".to_string(),
                model: "Virtual Panel".to_string(),
            },
        );
        let _output_global = output.create_global::<Self>(dh);
        let mode = OutputMode {
            size: (MAX_WIDTH as i32, MAX_HEIGHT as i32).into(),
            refresh: (config.refresh_hz * 1000) as i32,
        };
        output.change_current_state(Some(mode), Some(Transform::Normal), Some(Scale::Integer(1)), Some((0, 0).into()));
        output.set_preferred(mode);

        let input = InputState::new(&config);
        let frame_interval = Duration::from_micros(1_000_000 / config.refresh_hz.max(1) as u64);

        Ok(GtaWm {
            display_handle: dh.clone(),
            config,
            start: Instant::now(),
            compositor_state,
            xdg_shell_state,
            shm_state,
            output_manager_state,
            seat_state,
            data_device_state,
            seat,
            keyboard,
            pointer,
            output,
            slots: Default::default(),
            waiting: Vec::new(),
            popups: Vec::new(),
            grabbed_popups: Vec::new(),
            frame_pending: Vec::new(),
            ipc,
            input,
            focused_slot: None,
            last_composite: Instant::now(),
            apps: Vec::new(),
            apps_generation: 0,
            apps_scanned: None,
            tray: crate::tray::start(),
            frame_interval,
        })
    }

    pub fn now_ms(&self) -> u32 {
        self.start.elapsed().as_millis() as u32
    }

    /// Tick principal (cada ~2 ms): entrada de baja latencia + composición a `refresh_hz`.
    pub fn tick(&mut self) {
        self.refresh_apps();
        crate::input::check_client_liveness(self);
        crate::input::process_events(self);
        if self.last_composite.elapsed() >= self.frame_interval {
            self.last_composite = Instant::now();
            self.popups.retain(|p| p.alive());
            self.grabbed_popups.retain(|s| s.is_alive());
            self.composite_tick();
            self.ipc.heartbeat();
        }
    }

    // -----------------------------------------------------------------------------------
    // Slots
    // -----------------------------------------------------------------------------------

    pub fn slot_of_surface(&self, surface: &WlSurface) -> Option<usize> {
        self.slots
            .iter()
            .position(|s| s.as_ref().is_some_and(|s| s.toplevel.wl_surface() == surface))
    }

    pub fn popup_for_surface(&self, surface: &WlSurface) -> Option<&PopupSurface> {
        self.popups.iter().find(|p| p.wl_surface() == surface)
    }

    /// Sube por subsuperficies y popups hasta encontrar el toplevel que ocupa un slot.
    pub fn root_slot(&self, surface: &WlSurface) -> Option<usize> {
        let mut current = surface.clone();
        for _ in 0..32 {
            while let Some(parent) = get_parent(&current) {
                current = parent;
            }
            if let Some(slot) = self.slot_of_surface(&current) {
                return Some(slot);
            }
            let popup = self.popup_for_surface(&current)?;
            current = popup.get_parent_surface()?;
        }
        None
    }

    fn free_slot(&self) -> Option<usize> {
        self.slots.iter().position(Option::is_none)
    }

    /// Ocupa el slot libre `index` con `toplevel` (el llamador comprueba `free_slot`).
    fn assign_slot(&mut self, index: usize, toplevel: ToplevelSurface) {
        let (title, app_id) = toplevel_title_app_id(&toplevel);
        self.ipc.slot_assign(index);
        self.ipc.write_meta(index, &title, &app_id, 0, 0, 0);
        self.ipc.set_slot_app(index, crate::apps::match_app(&self.apps, &app_id));
        info!(slot = index, %title, %app_id, "ventana asignada a slot");
        self.slots[index] = Some(WindowSlot {
            toplevel,
            dirty: true,
            mapped: false,
            title,
            app_id,
            maximized: false,
            canvas: (0, 0).into(),
        });
    }

    fn release_slot(&mut self, index: usize) {
        if self.slots[index].take().is_none() {
            return;
        }
        self.ipc.slot_free(index);
        info!(slot = index, "slot liberado");
        if self.focused_slot == Some(index) {
            self.set_keyboard_focus(None);
        }
        if self.input.pointer_slot == Some(index) {
            crate::input::pointer_leave(self);
        }
        self.waiting.retain(|t| t.alive());
        if !self.waiting.is_empty() {
            if let Some(free) = self.free_slot() {
                let next = self.waiting.remove(0);
                self.assign_slot(free, next);
            }
        }
    }

    pub fn refresh_slot_meta(&mut self, index: usize) {
        if let Some(slot) = self.slots[index].as_ref() {
            let flags = if slot.maximized { SLOT_FLAG_MAXIMIZED } else { 0 };
            self.ipc.set_slot_app(index, crate::apps::match_app(&self.apps, &slot.app_id));
            self.ipc.write_meta(
                index,
                &slot.title,
                &slot.app_id,
                slot.canvas.w.max(0) as u32,
                slot.canvas.h.max(0) as u32,
                flags,
            );
        }
    }

    pub fn set_keyboard_focus(&mut self, slot: Option<usize>) {
        let slot = slot.filter(|&i| i < MAX_SLOTS && self.slots[i].is_some());
        let surface = slot.and_then(|i| self.slots[i].as_ref()).map(|s| s.toplevel.wl_surface().clone());
        let serial = SERIAL_COUNTER.next_serial();
        let keyboard = self.keyboard.clone();
        keyboard.set_focus(self, surface, serial);

        for (i, entry) in self.slots.iter().enumerate() {
            if let Some(window) = entry {
                let active = Some(i) == slot;
                window.toplevel.with_pending_state(|state| {
                    if active {
                        state.states.set(xdg_toplevel::State::Activated);
                    } else {
                        state.states.unset(xdg_toplevel::State::Activated);
                    }
                });
                if window.toplevel.is_initial_configure_sent() {
                    window.toplevel.send_pending_configure();
                }
            }
        }
        self.focused_slot = slot;
        self.ipc.set_focused_slot(slot);
    }

    pub fn close_slot(&mut self, index: usize) {
        if let Some(window) = self.slots.get(index).and_then(|s| s.as_ref()) {
            window.toplevel.send_close();
        }
    }

    pub fn resize_slot(&mut self, index: usize, width: i32, height: i32) {
        let width = width.clamp(64, MAX_WIDTH as i32);
        let height = height.clamp(64, MAX_HEIGHT as i32);
        if let Some(window) = self.slots.get(index).and_then(|s| s.as_ref()) {
            window.toplevel.with_pending_state(|state| {
                state.size = Some((width, height).into());
            });
            if window.toplevel.is_initial_configure_sent() {
                window.toplevel.send_pending_configure();
            }
        }
    }

    // -----------------------------------------------------------------------------------
    // Lanzamiento de aplicaciones dentro de la sesión `wayland-gta`
    // -----------------------------------------------------------------------------------

    /// Relee el catálogo de aplicaciones (al arrancar y cada minuto) y lo publica si cambió.
    pub fn refresh_apps(&mut self) {
        if self.apps_scanned.is_some_and(|t| t.elapsed() < Duration::from_secs(60)) {
            return;
        }
        self.apps_scanned = Some(Instant::now());
        let apps = crate::apps::scan();
        if apps != self.apps || self.apps_generation == 0 {
            let names: Vec<String> = apps.iter().map(|a| a.name.clone()).collect();
            self.apps_generation = self.ipc.write_app_table(&names);
            info!(count = apps.len(), "catálogo de aplicaciones publicado");
            // Panel de Plasma del usuario: icono de Kickoff y "escritorio normal" van detrás de
            // los iconos de las apps en el archivo de iconos.
            let panel = crate::panel::read_plasma();
            let mut extras = Vec::new();
            let kickoff = panel.kickoff_icon.clone().map(|k| {
                extras.push(crate::panel::kickoff_path(&panel).map(|p| p.display().to_string()).unwrap_or(k));
                apps.len()
            });
            let switch_index = apps.len() + extras.len();
            extras.push("user-desktop".to_string());
            // Foto del usuario (cabecera del menú de aplicaciones, como Kickoff).
            let home = std::env::var("HOME").unwrap_or_default();
            let user = std::env::var("USER").unwrap_or_default();
            let face = [format!("{home}/.face.icon"), format!("{home}/.face"), format!("/var/lib/AccountsService/icons/{user}")]
                .into_iter()
                .find(|p| std::path::Path::new(p).is_file())
                .map(|p| {
                    extras.push(p);
                    apps.len() + extras.len() - 1
                });
            crate::icons::write_file(self.apps_generation, &apps, &extras);
            // Nombre a mostrar (campo GECOS de /etc/passwd), como en la cabecera de Kickoff.
            let display = std::fs::read_to_string("/etc/passwd")
                .ok()
                .and_then(|t| {
                    t.lines()
                        .find(|l| l.starts_with(&format!("{user}:")))
                        .and_then(|l| l.split(':').nth(4))
                        .map(|g| g.split(',').next().unwrap_or("").to_string())
                })
                .filter(|g| !g.is_empty())
                .unwrap_or_else(|| user.clone());
            crate::panel::write_file(self.apps_generation, &panel, &apps, kickoff, switch_index, face, &display);
            self.apps = apps;
            for i in 0..MAX_SLOTS {
                self.refresh_slot_meta(i);
            }
        }
    }

    /// Lanza la aplicación `index` del catálogo si GTA vio la misma generación.
    pub fn spawn_app(&self, index: i32, generation: u32) {
        if generation != self.apps_generation {
            warn!(index, generation, current = self.apps_generation, "catálogo desfasado: no se lanza");
            return;
        }
        match usize::try_from(index).ok().and_then(|i| self.apps.get(i)) {
            Some(app) => self.spawn_command(&app.exec),
            None => warn!(index, "aplicación inexistente"),
        }
    }

    /// Pasa al escritorio normal de KDE (minimiza GTA): comando del usuario o el instalado.
    pub fn switch_to_desktop(&self) {
        let cmd = std::env::var("GTA_WM_SWITCH_CMD").unwrap_or_else(|_| {
            format!("{}/.local/share/gta-escritorio/gta-escritorio normal", std::env::var("HOME").unwrap_or_default())
        });
        info!(%cmd, "cambio al escritorio normal");
        // Sin el entorno Wayland del compositor: es una orden para el escritorio real.
        match Command::new("/bin/sh").arg("-c").arg(&cmd).stdin(Stdio::null()).spawn() {
            Ok(mut child) => {
                std::thread::spawn(move || {
                    let _ = child.wait();
                });
            }
            Err(err) => warn!(%cmd, %err, "no se pudo cambiar de escritorio"),
        }
    }

    pub fn spawn_terminal(&self) {
        let cmd = self.config.terminal.clone();
        self.spawn_command(&cmd);
    }

    pub fn spawn_command(&self, cmd: &str) {
        use std::os::unix::process::CommandExt;
        info!(%cmd, "lanzando aplicación");
        let result = Command::new("/bin/sh")
            .arg("-c")
            .arg(cmd)
            .env("WAYLAND_DISPLAY", &self.config.socket_name)
            .env("XDG_SESSION_TYPE", "wayland")
            .env("GDK_BACKEND", "wayland")
            .env("QT_QPA_PLATFORM", "wayland")
            .env("MOZ_ENABLE_WAYLAND", "1")
            .env("SDL_VIDEODRIVER", "wayland")
            .env("ELECTRON_OZONE_PLATFORM_HINT", "wayland")
            .env("_JAVA_AWT_WM_NONREPARENTING", "1")
            // Sin DISPLAY: las apps no deben caer en el Xwayland de gamescope.
            .env_remove("DISPLAY")
            .stdin(Stdio::null())
            .process_group(0)
            .spawn();
        match result {
            Ok(mut child) => {
                // Hilo recolector: evita procesos zombi sin depender de SIGCHLD.
                std::thread::spawn(move || {
                    let _ = child.wait();
                });
            }
            Err(err) => warn!(%cmd, %err, "no se pudo lanzar"),
        }
    }

    // -----------------------------------------------------------------------------------
    // Commit: copia de buffers wl_shm
    // -----------------------------------------------------------------------------------

    fn handle_commit(&mut self, surface: &WlSurface) {
        let mut root = surface.clone();
        while let Some(parent) = get_parent(&root) {
            root = parent;
        }

        let mut needs_frame: Vec<WlSurface> = Vec::new();
        with_surface_tree_upward(
            &root,
            (),
            |_, _, _| TraversalAction::DoChildren(()),
            |surf, states, _| {
                states
                    .data_map
                    .insert_if_missing(|| RefCell::new(SurfaceBuffer::default()));
                let mut guard = states.cached_state.get::<SurfaceAttributes>();
                let attrs = guard.current();
                if let Some(assignment) = attrs.buffer.take() {
                    let cell = states.data_map.get::<RefCell<SurfaceBuffer>>().unwrap();
                    let mut sb = cell.borrow_mut();
                    match assignment {
                        BufferAssignment::NewBuffer(buffer) => {
                            if !import_shm_buffer(&buffer, &mut sb) {
                                debug!("buffer no wl_shm o formato no soportado: ignorado");
                            }
                            buffer.release();
                        }
                        BufferAssignment::Removed => {
                            sb.mapped = false;
                            sb.width = 0;
                            sb.height = 0;
                            sb.pixels.clear();
                        }
                    }
                }
                if !attrs.frame_callbacks.is_empty() {
                    needs_frame.push(surf.clone());
                }
            },
            |_, _, _| true,
        );
        for s in needs_frame {
            if !self.frame_pending.contains(&s) {
                self.frame_pending.push(s);
            }
        }

        // Configure inicial de xdg (debe enviarse en respuesta al primer commit).
        if let Some(toplevel) = self
            .xdg_shell_state
            .toplevel_surfaces()
            .iter()
            .find(|t| t.wl_surface() == surface)
            .cloned()
        {
            if !toplevel.is_initial_configure_sent() {
                toplevel.send_configure();
            }
        }
        if let Some(popup) = self.popup_for_surface(surface).cloned() {
            if !popup.is_initial_configure_sent() {
                if let Err(err) = popup.send_configure() {
                    warn!(?err, "configure de popup fallido");
                }
            }
        }

        if let Some(slot) = self.root_slot(surface) {
            if let Some(window) = self.slots[slot].as_mut() {
                window.dirty = true;
            }
        }
    }

    // -----------------------------------------------------------------------------------
    // Composición por CPU hacia la memoria compartida
    // -----------------------------------------------------------------------------------

    fn popups_of_slot(&self, slot: usize) -> Vec<PopupSurface> {
        self.popups
            .iter()
            .filter(|p| p.alive() && self.root_slot(p.wl_surface()) == Some(slot))
            .cloned()
            .collect()
    }

    /// Origen de la superficie del popup en coordenadas de la superficie raíz del toplevel.
    pub fn popup_origin(&self, popup: &PopupSurface) -> Option<Point<i32, Logical>> {
        self.popup_origin_depth(popup, 0)
    }

    fn popup_origin_depth(&self, popup: &PopupSurface, depth: u32) -> Option<Point<i32, Logical>> {
        if depth > 16 {
            return None;
        }
        let parent = popup.get_parent_surface()?;
        let parent_origin = self.surface_origin(&parent, depth)?;
        let parent_geo = window_geometry(&parent).map(|g| g.loc).unwrap_or_default();
        let popup_geo = with_states(popup.wl_surface(), |states| {
            states
                .data_map
                .get::<XdgPopupSurfaceData>()
                .map(|d| d.lock().unwrap().current.geometry)
        })
        .unwrap_or_default();
        let own_geo = window_geometry(popup.wl_surface()).map(|g| g.loc).unwrap_or_default();
        Some(parent_origin + parent_geo + popup_geo.loc - own_geo)
    }

    /// Origen de una superficie (toplevel, popup o subsuperficie) en coordenadas raíz.
    fn surface_origin(&self, surface: &WlSurface, depth: u32) -> Option<Point<i32, Logical>> {
        if self.slot_of_surface(surface).is_some() {
            return Some((0, 0).into());
        }
        if let Some(popup) = self.popup_for_surface(surface) {
            return self.popup_origin_depth(popup, depth + 1);
        }
        let parent = get_parent(surface)?;
        let parent_origin = self.surface_origin(&parent, depth + 1)?;
        let offset = with_states(surface, |states| {
            states.cached_state.get::<SubsurfaceCachedState>().current().location
        });
        Some(parent_origin + offset)
    }

    /// Geometría del popup tras aplicar las reglas de restricción del positioner contra
    /// el área visible del toplevel (el lienzo que se exporta a GTA).
    fn constrained_popup_geometry(&self, popup: &PopupSurface, positioner: &PositionerState) -> Rectangle<i32, Logical> {
        let fallback = positioner.get_geometry();
        let Some(parent) = popup.get_parent_surface() else {
            return fallback;
        };
        let Some(slot) = self.root_slot(&parent) else {
            return fallback;
        };
        let Some(window) = self.slots[slot].as_ref() else {
            return fallback;
        };
        let root = window.toplevel.wl_surface();
        let root_rect = window_geometry(root)
            .or_else(|| surface_size(root).map(Rectangle::from_size))
            .unwrap_or_else(|| Rectangle::from_size((MAX_WIDTH as i32, MAX_HEIGHT as i32).into()));
        let Some(parent_origin) = self.surface_origin(&parent, 0) else {
            return fallback;
        };
        let parent_geo = window_geometry(&parent).map(|g| g.loc).unwrap_or_default();
        let parent_window_origin = parent_origin + parent_geo;
        let target = Rectangle::new(root_rect.loc - parent_window_origin, root_rect.size);
        positioner.get_unconstrained_geometry(target)
    }

    fn composite_tick(&mut self) {
        for index in 0..MAX_SLOTS {
            let (root, dirty, was_mapped) = match self.slots[index].as_ref() {
                Some(w) => (w.toplevel.wl_surface().clone(), w.dirty, w.mapped),
                None => continue,
            };
            if !dirty {
                continue;
            }
            if let Some(w) = self.slots[index].as_mut() {
                w.dirty = false;
            }

            let Some(main_size) = surface_size(&root) else {
                if was_mapped {
                    if let Some(w) = self.slots[index].as_mut() {
                        w.mapped = false;
                    }
                    self.ipc.slot_set_state(index, SLOT_PENDING);
                }
                continue;
            };

            let geo = window_geometry(&root).unwrap_or_else(|| Rectangle::from_size(main_size));
            let width = geo.size.w.clamp(1, MAX_WIDTH as i32);
            let height = geo.size.h.clamp(1, MAX_HEIGHT as i32);
            let offset = Point::<i32, Logical>::from((-geo.loc.x, -geo.loc.y));

            let popup_draws: Vec<(WlSurface, Point<i32, Logical>)> = self
                .popups_of_slot(index)
                .into_iter()
                .filter_map(|p| self.popup_origin(&p).map(|o| (p.wl_surface().clone(), o + offset)))
                .collect();

            let opaque = {
                let canvas = self.ipc.back_pixels(index, width as u32, height as u32);
                canvas.fill(0);
                blit_tree(&root, offset, canvas, width, height);
                for (surface, origin) in &popup_draws {
                    blit_tree(surface, *origin, canvas, width, height);
                }
                popup_draws.is_empty() && tree_is_single_opaque(&root, main_size, geo)
            };
            self.ipc.publish(index, width as u32, height as u32, opaque);

            let mut meta_changed = false;
            if let Some(w) = self.slots[index].as_mut() {
                if !w.mapped {
                    w.mapped = true;
                    meta_changed = true;
                }
                if w.canvas != Size::from((width, height)) {
                    w.canvas = (width, height).into();
                    meta_changed = true;
                }
            }
            if meta_changed {
                self.refresh_slot_meta(index);
                self.ipc.slot_set_state(index, SLOT_MAPPED);
            }
        }

        // Frame callbacks a la cadencia de composición: limita a los clientes a refresh_hz.
        let time = self.now_ms();
        for surface in self.frame_pending.drain(..) {
            if !surface.is_alive() {
                continue;
            }
            with_states(&surface, |states| {
                let mut guard = states.cached_state.get::<SurfaceAttributes>();
                for callback in guard.current().frame_callbacks.drain(..) {
                    callback.done(time);
                }
            });
        }
    }

    // -----------------------------------------------------------------------------------
    // Hit-testing para la entrada
    // -----------------------------------------------------------------------------------

    /// Rectángulo exportado (geometría de ventana) del slot, en coordenadas de la raíz.
    pub fn slot_canvas_rect(&self, slot: usize) -> Option<Rectangle<i32, Logical>> {
        let window = self.slots.get(slot)?.as_ref()?;
        let root = window.toplevel.wl_surface();
        let main = surface_size(root)?;
        let geo = window_geometry(root).unwrap_or_else(|| Rectangle::from_size(main));
        Some(Rectangle::new(
            geo.loc,
            (geo.size.w.clamp(1, MAX_WIDTH as i32), geo.size.h.clamp(1, MAX_HEIGHT as i32)).into(),
        ))
    }

    /// Superficie bajo el punto (coordenadas raíz) y su origen en coordenadas raíz.
    pub fn surface_under(&self, slot: usize, point: Point<f64, Logical>) -> Option<(WlSurface, Point<i32, Logical>)> {
        let window = self.slots.get(slot)?.as_ref()?;
        for popup in self.popups_of_slot(slot).iter().rev() {
            if let Some(origin) = self.popup_origin(popup) {
                if let Some(hit) = under_tree(popup.wl_surface(), origin, point) {
                    return Some(hit);
                }
            }
        }
        under_tree(window.toplevel.wl_surface(), (0, 0).into(), point)
    }

    pub fn is_popup_surface(&self, surface: &WlSurface) -> bool {
        let mut current = surface.clone();
        while let Some(parent) = get_parent(&current) {
            current = parent;
        }
        self.popup_for_surface(&current).is_some()
    }

    /// Cierra (popup_done) los popups con grab del slot; se llama al pulsar fuera de ellos.
    pub fn dismiss_grabbed_popups(&mut self, slot: usize) {
        let to_dismiss: Vec<PopupSurface> = self
            .popups_of_slot(slot)
            .into_iter()
            .filter(|p| self.grabbed_popups.contains(p.wl_surface()))
            .rev()
            .collect();
        for popup in to_dismiss {
            popup.send_popup_done();
            self.grabbed_popups.retain(|s| s != popup.wl_surface());
        }
    }
}

// ---------------------------------------------------------------------------------------
// Utilidades de superficie
// ---------------------------------------------------------------------------------------

fn toplevel_title_app_id(toplevel: &ToplevelSurface) -> (String, String) {
    with_states(toplevel.wl_surface(), |states| {
        states
            .data_map
            .get::<XdgToplevelSurfaceData>()
            .map(|d| {
                let d = d.lock().unwrap();
                (d.title.clone().unwrap_or_default(), d.app_id.clone().unwrap_or_default())
            })
            .unwrap_or_default()
    })
}

pub fn window_geometry(surface: &WlSurface) -> Option<Rectangle<i32, Logical>> {
    with_states(surface, |states| {
        states.cached_state.get::<SurfaceCachedState>().current().geometry
    })
    .filter(|g| g.size.w > 0 && g.size.h > 0)
}

pub fn surface_size(surface: &WlSurface) -> Option<Size<i32, Logical>> {
    with_states(surface, |states| {
        states
            .data_map
            .get::<RefCell<SurfaceBuffer>>()
            .and_then(|cell| {
                let sb = cell.borrow();
                (sb.mapped && sb.width > 0 && sb.height > 0).then(|| Size::from((sb.width, sb.height)))
            })
    })
}

fn subsurface_location(states: &SurfaceData, parent_loc: Point<i32, Logical>) -> Point<i32, Logical> {
    if states.role == Some("subsurface") {
        parent_loc + states.cached_state.get::<SubsurfaceCachedState>().current().location
    } else {
        parent_loc
    }
}

/// Copia un wl_buffer wl_shm (ARGB8888/XRGB8888) a la copia privada de la superficie.
fn import_shm_buffer(buffer: &WlBuffer, sb: &mut SurfaceBuffer) -> bool {
    let result = with_buffer_contents(buffer, |ptr, len, data| {
        let opaque = match data.format {
            wl_shm::Format::Argb8888 => false,
            wl_shm::Format::Xrgb8888 => true,
            _ => return false,
        };
        if data.width <= 0 || data.height <= 0 || data.stride < data.width * 4 || data.offset < 0 {
            return false;
        }
        let (w, h, stride, offset) = (
            data.width as usize,
            data.height as usize,
            data.stride as usize,
            data.offset as usize,
        );
        let needed = offset + stride * (h - 1) + w * 4;
        if needed > len {
            return false;
        }
        sb.pixels.resize(w * h * 4, 0);
        for y in 0..h {
            // SAFETY: rango validado contra `len` arriba.
            let src = unsafe { std::slice::from_raw_parts(ptr.add(offset + y * stride), w * 4) };
            let dst = &mut sb.pixels[y * w * 4..(y + 1) * w * 4];
            dst.copy_from_slice(src);
            if opaque {
                for px in dst.chunks_exact_mut(4) {
                    px[3] = 0xFF;
                }
            }
        }
        sb.width = w as i32;
        sb.height = h as i32;
        sb.opaque = opaque;
        sb.mapped = true;
        true
    });
    result.unwrap_or(false)
}

/// Dibuja un árbol de superficies (orden Z de subsuperficies respetado por smithay).
fn blit_tree(root: &WlSurface, origin: Point<i32, Logical>, canvas: &mut [u8], cw: i32, ch: i32) {
    with_surface_tree_downward(
        root,
        origin,
        |_, states, loc| TraversalAction::DoChildren(subsurface_location(states, *loc)),
        |_, states, loc| {
            let loc = subsurface_location(states, *loc);
            if let Some(cell) = states.data_map.get::<RefCell<SurfaceBuffer>>() {
                let sb = cell.borrow();
                if sb.mapped {
                    blit_over(&sb, loc, canvas, cw, ch);
                }
            }
        },
        |_, _, _| true,
    );
}

/// Composición "source over" con alfa premultiplicado (formato nativo de wl_shm ARGB8888).
fn blit_over(src: &SurfaceBuffer, loc: Point<i32, Logical>, dst: &mut [u8], dw: i32, dh: i32) {
    let x0 = loc.x.max(0);
    let y0 = loc.y.max(0);
    let x1 = (loc.x + src.width).min(dw);
    let y1 = (loc.y + src.height).min(dh);
    if x0 >= x1 || y0 >= y1 {
        return;
    }
    let span = ((x1 - x0) * 4) as usize;
    for y in y0..y1 {
        let sy = (y - loc.y) as usize;
        let s_start = (sy * src.width as usize + (x0 - loc.x) as usize) * 4;
        let d_start = ((y * dw + x0) * 4) as usize;
        let srow = &src.pixels[s_start..s_start + span];
        let drow = &mut dst[d_start..d_start + span];
        if src.opaque {
            drow.copy_from_slice(srow);
            continue;
        }
        for (d, s) in drow.chunks_exact_mut(4).zip(srow.chunks_exact(4)) {
            let a = s[3] as u32;
            if a == 255 {
                d.copy_from_slice(s);
            } else if a != 0 {
                let inv = 255 - a;
                for c in 0..4 {
                    let v = s[c] as u32 + (d[c] as u32 * inv + 127) / 255;
                    d[c] = v.min(255) as u8;
                }
            }
        }
    }
}

/// true si el lienzo está cubierto por una única superficie opaca (permite a GTA
/// desactivar la mezcla alfa para esa ventana).
fn tree_is_single_opaque(root: &WlSurface, main: Size<i32, Logical>, geo: Rectangle<i32, Logical>) -> bool {
    let mut count = 0u32;
    let mut opaque = false;
    with_surface_tree_downward(
        root,
        (),
        |_, _, _| TraversalAction::DoChildren(()),
        |_, states, _| {
            if let Some(cell) = states.data_map.get::<RefCell<SurfaceBuffer>>() {
                let sb = cell.borrow();
                if sb.mapped {
                    count += 1;
                    opaque = sb.opaque;
                }
            }
        },
        |_, _, _| true,
    );
    count == 1
        && opaque
        && geo.loc.x >= 0
        && geo.loc.y >= 0
        && geo.loc.x + geo.size.w <= main.w
        && geo.loc.y + geo.size.h <= main.h
}

fn under_tree(
    root: &WlSurface,
    origin: Point<i32, Logical>,
    point: Point<f64, Logical>,
) -> Option<(WlSurface, Point<i32, Logical>)> {
    let mut found = None;
    with_surface_tree_downward(
        root,
        origin,
        |_, states, loc| TraversalAction::DoChildren(subsurface_location(states, *loc)),
        |surface, states, loc| {
            let loc = subsurface_location(states, *loc);
            let Some(cell) = states.data_map.get::<RefCell<SurfaceBuffer>>() else {
                return;
            };
            let sb = cell.borrow();
            if !sb.mapped {
                return;
            }
            let local = point - loc.to_f64();
            if local.x < 0.0 || local.y < 0.0 || local.x >= sb.width as f64 || local.y >= sb.height as f64 {
                return;
            }
            let mut guard = states.cached_state.get::<SurfaceAttributes>();
            let accepts = guard
                .current()
                .input_region
                .as_ref()
                .map_or(true, |region| region.contains(local.to_i32_floor()));
            if accepts {
                // El recorrido va de abajo a arriba: la última coincidencia es la superior.
                found = Some((surface.clone(), loc));
            }
        },
        |_, _, _| true,
    );
    found
}

// ---------------------------------------------------------------------------------------
// Implementación de los handlers de smithay
// ---------------------------------------------------------------------------------------

impl CompositorHandler for GtaWm {
    fn compositor_state(&mut self) -> &mut CompositorState {
        &mut self.compositor_state
    }

    fn client_compositor_state<'a>(&self, client: &'a Client) -> &'a CompositorClientState {
        &client
            .get_data::<ClientState>()
            .expect("todos los clientes se insertan con ClientState")
            .compositor_state
    }

    fn commit(&mut self, surface: &WlSurface) {
        self.handle_commit(surface);
    }
}

impl BufferHandler for GtaWm {
    fn buffer_destroyed(&mut self, _buffer: &WlBuffer) {}
}

impl ShmHandler for GtaWm {
    fn shm_state(&self) -> &ShmState {
        &self.shm_state
    }
}

impl XdgShellHandler for GtaWm {
    fn xdg_shell_state(&mut self) -> &mut XdgShellState {
        &mut self.xdg_shell_state
    }

    fn new_toplevel(&mut self, surface: ToplevelSurface) {
        let (w, h) = (self.config.default_width, self.config.default_height);
        surface.with_pending_state(|state| {
            state.size = Some((w, h).into());
            state.bounds = Some((MAX_WIDTH as i32, MAX_HEIGHT as i32).into());
        });
        self.output.enter(surface.wl_surface());
        match self.free_slot() {
            Some(index) => self.assign_slot(index, surface),
            None => {
                warn!("los {MAX_SLOTS} slots están ocupados: la ventana queda en espera");
                self.waiting.push(surface);
            }
        }
    }

    fn new_popup(&mut self, surface: PopupSurface, positioner: PositionerState) {
        let geometry = self.constrained_popup_geometry(&surface, &positioner);
        surface.with_pending_state(|state| {
            state.geometry = geometry;
            state.positioner = positioner;
        });
        self.output.enter(surface.wl_surface());
        self.popups.push(surface);
    }

    fn reposition_request(&mut self, surface: PopupSurface, positioner: PositionerState, token: u32) {
        let geometry = self.constrained_popup_geometry(&surface, &positioner);
        surface.with_pending_state(|state| {
            state.geometry = geometry;
            state.positioner = positioner;
        });
        surface.send_repositioned(token);
        if let Err(err) = surface.send_pending_configure() {
            warn!(?err, "reposition de popup fallido");
        }
    }

    fn grab(&mut self, surface: PopupSurface, _seat: WlSeat, _serial: Serial) {
        // Grab simplificado: el popup se cierra si se pulsa fuera de él (ver input.rs).
        let wl = surface.wl_surface().clone();
        if !self.grabbed_popups.contains(&wl) {
            self.grabbed_popups.push(wl);
        }
    }

    fn maximize_request(&mut self, surface: ToplevelSurface) {
        // Con el escritorio plano de GTA, maximizada = su área de trabajo (pantalla menos la
        // barra de tareas) para verse a resolución nativa; si no, el máximo del IPC.
        let (mw, mh) = self.ipc.work_area().unwrap_or((MAX_WIDTH as i32, MAX_HEIGHT as i32));
        surface.with_pending_state(|state| {
            state.states.set(xdg_toplevel::State::Maximized);
            state.size = Some((mw, mh).into());
        });
        if surface.is_initial_configure_sent() {
            surface.send_pending_configure();
        }
        if let Some(slot) = self.slot_of_surface(surface.wl_surface()) {
            if let Some(w) = self.slots[slot].as_mut() {
                w.maximized = true;
            }
            self.refresh_slot_meta(slot);
        }
    }

    fn unmaximize_request(&mut self, surface: ToplevelSurface) {
        let (w, h) = (self.config.default_width, self.config.default_height);
        surface.with_pending_state(|state| {
            state.states.unset(xdg_toplevel::State::Maximized);
            state.size = Some((w, h).into());
        });
        if surface.is_initial_configure_sent() {
            surface.send_pending_configure();
        }
        if let Some(slot) = self.slot_of_surface(surface.wl_surface()) {
            if let Some(win) = self.slots[slot].as_mut() {
                win.maximized = false;
            }
            self.refresh_slot_meta(slot);
        }
    }

    fn fullscreen_request(&mut self, surface: ToplevelSurface, _output: Option<WlOutput>) {
        surface.with_pending_state(|state| {
            state.states.set(xdg_toplevel::State::Fullscreen);
            state.size = Some((MAX_WIDTH as i32, MAX_HEIGHT as i32).into());
        });
        if surface.is_initial_configure_sent() {
            surface.send_pending_configure();
        }
    }

    fn unfullscreen_request(&mut self, surface: ToplevelSurface) {
        let (w, h) = (self.config.default_width, self.config.default_height);
        surface.with_pending_state(|state| {
            state.states.unset(xdg_toplevel::State::Fullscreen);
            state.size = Some((w, h).into());
        });
        if surface.is_initial_configure_sent() {
            surface.send_pending_configure();
        }
    }

    fn move_request(&mut self, surface: ToplevelSurface, _seat: WlSeat, _serial: Serial) {
        if let Some(slot) = self.slot_of_surface(surface.wl_surface()) {
            self.ipc.request_move(slot);
        }
    }

    fn resize_request(
        &mut self,
        surface: ToplevelSurface,
        _seat: WlSeat,
        _serial: Serial,
        edges: xdg_toplevel::ResizeEdge,
    ) {
        if let Some(slot) = self.slot_of_surface(surface.wl_surface()) {
            self.ipc.request_resize(slot, edges as u32);
        }
    }

    fn minimize_request(&mut self, surface: ToplevelSurface) {
        if let Some(slot) = self.slot_of_surface(surface.wl_surface()) {
            self.ipc.request_minimize(slot);
        }
    }

    fn toplevel_destroyed(&mut self, surface: ToplevelSurface) {
        self.waiting.retain(|t| t != &surface);
        if let Some(slot) = self.slot_of_surface(surface.wl_surface()) {
            self.release_slot(slot);
        }
    }

    fn popup_destroyed(&mut self, surface: PopupSurface) {
        if let Some(slot) = self.root_slot(surface.wl_surface()) {
            if let Some(w) = self.slots[slot].as_mut() {
                w.dirty = true;
            }
        }
        self.grabbed_popups.retain(|s| s != surface.wl_surface());
        self.popups.retain(|p| p != &surface);
    }

    fn title_changed(&mut self, surface: ToplevelSurface) {
        if let Some(slot) = self.slot_of_surface(surface.wl_surface()) {
            let (title, app_id) = toplevel_title_app_id(&surface);
            if let Some(w) = self.slots[slot].as_mut() {
                w.title = title;
                w.app_id = app_id;
            }
            self.refresh_slot_meta(slot);
        }
    }

    fn app_id_changed(&mut self, surface: ToplevelSurface) {
        self.title_changed(surface);
    }
}

impl SeatHandler for GtaWm {
    type KeyboardFocus = WlSurface;
    type PointerFocus = WlSurface;
    type TouchFocus = WlSurface;

    fn seat_state(&mut self) -> &mut SeatState<Self> {
        &mut self.seat_state
    }

    fn focus_changed(&mut self, seat: &Seat<Self>, focused: Option<&WlSurface>) {
        let dh = &self.display_handle;
        let client = focused.and_then(|s| dh.get_client(s.id()).ok());
        set_data_device_focus(dh, seat, client);
    }

    fn cursor_image(&mut self, _seat: &Seat<Self>, _image: CursorImageStatus) {
        // El cursor lo dibuja el plugin de GTA sobre el plano 3D.
    }
}

impl SelectionHandler for GtaWm {
    type SelectionUserData = ();
}

impl DataDeviceHandler for GtaWm {
    fn data_device_state(&self) -> &DataDeviceState {
        &self.data_device_state
    }
}

impl ClientDndGrabHandler for GtaWm {}
impl ServerDndGrabHandler for GtaWm {}

impl OutputHandler for GtaWm {}

delegate_compositor!(GtaWm);
delegate_shm!(GtaWm);
delegate_xdg_shell!(GtaWm);
delegate_seat!(GtaWm);
delegate_data_device!(GtaWm);
delegate_output!(GtaWm);
