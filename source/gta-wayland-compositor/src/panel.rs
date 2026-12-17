//! Panel de KDE Plasma del usuario, replicado en la barra de tareas de GTA: icono del menú de
//! aplicaciones (Kickoff), aplicaciones ancladas en el gestor de tareas y formato del reloj.
//!
//! Se escribe en /dev/shm/gta_wayland_panel (texto, una clave por línea) para el plugin:
//!   generation=<generación del catálogo>
//!   kickoff_icon=<índice en el archivo de iconos o -1>
//!   switch_icon=<índice del icono "escritorio normal">
//!   showdesktop=1          (el panel tiene "mostrar escritorio")
//!   pager=1                (el panel tiene paginador)
//!   clock24=1  longdate=1
//!   pinned=<índice>;<índice>;...   (índices del catálogo, en el orden del panel)

use std::fs;
use std::path::PathBuf;
use std::process::Command;

use tracing::{info, warn};

use crate::apps::{match_app, AppEntry};

pub const PANEL_PATH: &str = "/dev/shm/gta_wayland_panel";

#[derive(Default, Debug, Clone)]
pub struct PanelConfig {
    pub kickoff_icon: Option<String>,
    pub launchers: Vec<String>,
    pub pager: bool,
    pub showdesktop: bool,
    pub clock24: bool,
    pub longdate: bool,
}

fn home() -> String {
    std::env::var("HOME").unwrap_or_default()
}

/// Lee el panel de la pantalla principal de plasma-org.kde.plasma.desktop-appletsrc.
pub fn read_plasma() -> PanelConfig {
    let path = format!("{}/.config/plasma-org.kde.plasma.desktop-appletsrc", home());
    let Ok(text) = fs::read_to_string(&path) else {
        warn!(%path, "no se pudo leer la configuración de Plasma");
        return PanelConfig { clock24: true, ..Default::default() };
    };
    // Secciones -> líneas clave=valor
    let mut sections: Vec<(String, Vec<(String, String)>)> = Vec::new();
    for line in text.lines() {
        let line = line.trim();
        if line.starts_with('[') {
            sections.push((line.to_string(), Vec::new()));
        } else if let (Some(last), Some((k, v))) = (sections.last_mut(), line.split_once('=')) {
            last.1.push((k.to_string(), v.to_string()));
        }
    }
    let get = |sec: &str, key: &str| -> Option<String> {
        sections
            .iter()
            .find(|(s, _)| s == sec)
            .and_then(|(_, kv)| kv.iter().find(|(k, _)| k == key).map(|(_, v)| v.clone()))
    };
    // Panel: contenedor con plugin=org.kde.panel (preferible el de la pantalla 0).
    let mut panel_id: Option<String> = None;
    for (sec, kv) in &sections {
        let Some(id) = sec.strip_prefix("[Containments][").and_then(|r| r.strip_suffix(']')) else { continue };
        if id.contains(']') {
            continue;
        }
        let is_panel = kv.iter().any(|(k, v)| k == "plugin" && v == "org.kde.panel");
        let screen0 = kv.iter().any(|(k, v)| k == "lastScreen" && v == "0");
        if is_panel && (panel_id.is_none() || screen0) {
            panel_id = Some(id.to_string());
        }
    }
    let mut cfg = PanelConfig { clock24: true, ..Default::default() };
    let Some(pid) = panel_id else { return cfg };
    let base = format!("[Containments][{pid}][Applets][");
    for (sec, kv) in &sections {
        let Some(rest) = sec.strip_prefix(&base) else { continue };
        let Some(aid) = rest.strip_suffix(']') else { continue };
        if aid.contains(']') {
            continue;
        }
        let plugin = kv.iter().find(|(k, _)| k == "plugin").map(|(_, v)| v.as_str()).unwrap_or("");
        let applet = format!("{base}{aid}]");
        match plugin {
            "org.kde.plasma.kickoff" | "org.kde.plasma.kicker" | "org.kde.plasma.kickerdash" => {
                cfg.kickoff_icon = get(&format!("{applet}[Configuration][General]"), "icon");
            }
            "org.kde.plasma.icontasks" | "org.kde.plasma.taskmanager" => {
                if let Some(l) = get(&format!("{applet}[Configuration][General]"), "launchers") {
                    cfg.launchers = l.split(',').filter(|s| !s.is_empty()).map(str::to_string).collect();
                }
            }
            "org.kde.plasma.pager" => cfg.pager = true,
            "org.kde.plasma.showdesktop" => cfg.showdesktop = true,
            "org.kde.plasma.digitalclock" => {
                let ap = format!("{applet}[Configuration][Appearance]");
                cfg.clock24 = get(&ap, "use24hFormat").map(|v| v != "0").unwrap_or(true);
                cfg.longdate = get(&ap, "dateFormat").is_some_and(|v| v == "longDate");
            }
            _ => {}
        }
    }
    cfg
}

fn default_app(kind: &str) -> Option<String> {
    let out = match kind {
        "browser" => Command::new("xdg-settings").args(["get", "default-web-browser"]).output().ok()?,
        _ => return None,
    };
    let s = String::from_utf8_lossy(&out.stdout).trim().to_string();
    (!s.is_empty()).then_some(s)
}

/// Índice del catálogo para una entrada `launchers=` del gestor de tareas de Plasma.
fn resolve_launcher(apps: &[AppEntry], launcher: &str) -> Option<usize> {
    let stem = |s: &str| -> String {
        let name = s.rsplit('/').next().unwrap_or(s);
        name.strip_suffix(".desktop").unwrap_or(name).to_string()
    };
    if let Some(app) = launcher.strip_prefix("applications:") {
        return match_app(apps, &stem(app));
    }
    if let Some(file) = launcher.strip_prefix("file://") {
        return match_app(apps, &stem(file));
    }
    match launcher {
        "preferred://browser" => default_app("browser").and_then(|d| match_app(apps, &stem(&d))),
        "preferred://filemanager" => ["org.kde.dolphin", "dolphin", "org.gnome.Nautilus"]
            .iter()
            .find_map(|id| match_app(apps, id)),
        _ => None,
    }
}

/// Escribe el archivo del panel. `kickoff_index`/`switch_index` son los índices de esos iconos
/// en el archivo de iconos (después de los de las apps).
#[allow(clippy::too_many_arguments)]
pub fn write_file(
    generation: u32,
    cfg: &PanelConfig,
    apps: &[AppEntry],
    kickoff_index: Option<usize>,
    switch_index: usize,
    face_index: Option<usize>,
    user: &str,
) {
    let pinned: Vec<String> = cfg
        .launchers
        .iter()
        .filter_map(|l| resolve_launcher(apps, l))
        .map(|i| i.to_string())
        .collect();
    let text = format!(
        "generation={generation}\nkickoff_icon={}\nswitch_icon={switch_index}\nface_icon={}\nuser={user}\nshowdesktop={}\npager={}\nclock24={}\nlongdate={}\npinned={}\n",
        kickoff_index.map(|i| i as i64).unwrap_or(-1),
        face_index.map(|i| i as i64).unwrap_or(-1),
        cfg.showdesktop as u8,
        cfg.pager as u8,
        cfg.clock24 as u8,
        cfg.longdate as u8,
        pinned.join(";"),
    );
    let tmp = format!("{PANEL_PATH}.tmp");
    match fs::write(&tmp, text).and_then(|_| fs::rename(&tmp, PANEL_PATH)) {
        Ok(()) => info!(pinned = pinned.len(), of = cfg.launchers.len(), "panel de Plasma publicado"),
        Err(err) => warn!(%err, "no se pudo escribir el panel"),
    }
}

pub fn remove_file() {
    let _ = fs::remove_file(PANEL_PATH);
}

/// Ruta local de un icono de Kickoff que sea un archivo.
pub fn kickoff_path(cfg: &PanelConfig) -> Option<PathBuf> {
    let icon = cfg.kickoff_icon.as_ref()?;
    let p = PathBuf::from(icon.strip_prefix("file://").unwrap_or(icon));
    p.is_absolute().then_some(p)
}
