//! Catálogo de aplicaciones para el menú Inicio de GTA: lee los `.desktop` instalados
//! (sistema, usuario y flatpak) y se queda con los que tienen sentido en una sesión Wayland.

use std::collections::HashSet;
use std::fs;
use std::path::{Path, PathBuf};

pub const MAX_APPS: usize = 160;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AppEntry {
    pub name: String,
    pub exec: String,
    /// Valor de `Icon=` (nombre del tema o ruta).
    pub icon: String,
    /// Identificadores en minúsculas para casar ventanas (app_id) con su aplicación:
    /// nombre del .desktop, StartupWMClass y nombre del ejecutable.
    pub ids: Vec<String>,
}

/// Índice de la aplicación de una ventana según su app_id de xdg_toplevel.
pub fn match_app(apps: &[AppEntry], app_id: &str) -> Option<usize> {
    let id = app_id.to_lowercase();
    if id.is_empty() {
        return None;
    }
    // Primero el nombre del .desktop, luego StartupWMClass y por último el ejecutable: así
    // "steam" es Steam y no un acceso directo de un juego que ejecuta `steam steam://...`.
    (0..3).find_map(|k| apps.iter().position(|a| a.ids.get(k).is_some_and(|x| *x == id)))
}

pub fn data_dirs() -> Vec<PathBuf> {
    let mut dirs = Vec::new();
    let home = std::env::var("HOME").unwrap_or_default();
    let data_home = std::env::var("XDG_DATA_HOME")
        .ok()
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| format!("{home}/.local/share"));
    dirs.push(PathBuf::from(&data_home));
    dirs.push(PathBuf::from(format!("{data_home}/flatpak/exports/share")));
    let system = std::env::var("XDG_DATA_DIRS")
        .ok()
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| "/usr/local/share:/usr/share".to_string());
    dirs.extend(system.split(':').filter(|s| !s.is_empty()).map(PathBuf::from));
    // Por si el compositor se lanzó sin el entorno de la sesión gráfica.
    for extra in ["/var/lib/flatpak/exports/share", "/usr/local/share", "/usr/share"] {
        dirs.push(PathBuf::from(extra));
    }
    let mut seen = HashSet::new();
    dirs.retain(|d| seen.insert(d.clone()));
    dirs
}

/// Quita los códigos de campo de la línea Exec (%f, %U...), que no tienen sentido sin archivo.
fn clean_exec(exec: &str) -> String {
    let mut out = String::with_capacity(exec.len());
    let mut chars = exec.chars().peekable();
    while let Some(c) = chars.next() {
        if c == '%' {
            match chars.next() {
                Some('%') => out.push('%'),
                Some(_) | None => {}
            }
        } else {
            out.push(c);
        }
    }
    out.split_whitespace().collect::<Vec<_>>().join(" ")
}

fn parse(path: &Path) -> Option<AppEntry> {
    let text = fs::read_to_string(path).ok()?;
    let mut in_entry = false;
    let (mut name, mut name_es, mut exec) = (None, None, None);
    let (mut icon, mut wm_class) = (String::new(), None::<String>);
    let mut kind_ok = false;
    for line in text.lines() {
        let line = line.trim();
        if line.starts_with('[') {
            in_entry = line == "[Desktop Entry]";
            continue;
        }
        if !in_entry || line.starts_with('#') {
            continue;
        }
        let Some((key, value)) = line.split_once('=') else { continue };
        let (key, value) = (key.trim(), value.trim());
        match key {
            "Type" => kind_ok = value == "Application",
            "Name" => name = Some(value.to_string()),
            "Name[es]" | "Name[es_ES]" => {
                if name_es.is_none() || key == "Name[es]" {
                    name_es = Some(value.to_string());
                }
            }
            "Exec" => exec = Some(value.to_string()),
            "Icon" => icon = value.to_string(),
            "StartupWMClass" => wm_class = Some(value.to_lowercase()),
            "NoDisplay" | "Hidden" | "Terminal" if value.eq_ignore_ascii_case("true") => return None,
            "OnlyShowIn" if !value.split(';').any(|d| d == "KDE") => return None,
            "NotShowIn" if value.split(';').any(|d| d == "KDE") => return None,
            _ => {}
        }
    }
    if !kind_ok {
        return None;
    }
    let exec = clean_exec(&exec?);
    if exec.is_empty() {
        return None;
    }
    let name = name_es.or(name)?;
    let mut ids = Vec::new();
    if let Some(stem) = path.file_stem().and_then(|s| s.to_str()) {
        ids.push(stem.to_lowercase());
    }
    ids.push(wm_class.unwrap_or_default());
    if let Some(first) = exec.split_whitespace().next() {
        if let Some(base) = first.rsplit('/').next() {
            ids.push(base.to_lowercase());
        }
    }
    Some(AppEntry { name, exec, icon, ids })
}

/// Aplicaciones visibles, sin duplicados (gana la primera carpeta: la del usuario) y
/// ordenadas por nombre.
pub fn scan() -> Vec<AppEntry> {
    let mut ids = HashSet::new();
    let mut apps = Vec::new();
    for dir in data_dirs() {
        let Ok(entries) = fs::read_dir(dir.join("applications")) else { continue };
        let mut files: Vec<PathBuf> = entries.flatten().map(|e| e.path()).collect();
        files.sort();
        for path in files {
            if path.extension().and_then(|e| e.to_str()) != Some("desktop") {
                continue;
            }
            let id = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            if !ids.insert(id) {
                continue;
            }
            if let Some(app) = parse(&path) {
                apps.push(app);
            }
        }
    }
    apps.sort_by_key(|a| a.name.to_lowercase());
    apps.dedup_by(|a, b| a.name == b.name && a.exec == b.exec);
    apps.truncate(MAX_APPS);
    apps
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn exec_field_codes() {
        assert_eq!(clean_exec("firefox %u"), "firefox");
        assert_eq!(clean_exec("kwrite %U --new"), "kwrite --new");
        assert_eq!(clean_exec("echo 100%%"), "echo 100%");
    }
}
