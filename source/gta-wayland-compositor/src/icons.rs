//! Iconos de las aplicaciones del catálogo para la barra de tareas y el menú Inicio de GTA.
//!
//! Se buscan en los temas de iconos (hicolor, breeze, Adwaita, pixmaps), se rasterizan a
//! ICON_SIZE×ICON_SIZE (PNG con tiny-skia, SVG con resvg) y se escriben en un archivo de
//! /dev/shm que el plugin lee por la unidad Z: de Wine:
//!
//!   "GTIC" | generación u32 | número u32 | tamaño u32 | flags[número] (1 = hay icono)
//!   | píxeles[número][tamaño²] BGRA premultiplicado
//!
//! La generación es la del catálogo del IPC, así el plugin sabe si el archivo corresponde.

use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};

use resvg::tiny_skia::{FilterQuality, Pixmap, PixmapPaint, Transform};
use resvg::usvg;
use tracing::{info, warn};

use crate::apps::AppEntry;

pub const ICON_SIZE: u32 = 48;
pub const ICONS_PATH: &str = "/dev/shm/gta_wayland_icons";

fn icon_dirs() -> Vec<PathBuf> {
    let mut bases = crate::apps::data_dirs();
    if let Ok(home) = std::env::var("HOME") {
        bases.insert(0, PathBuf::from(format!("{home}/.icons")));
    }
    bases
}

/// Tema de iconos del usuario (kdeglobals [Icons] Theme) y los temas de los que hereda.
fn user_themes(bases: &[PathBuf]) -> Vec<String> {
    let home = std::env::var("HOME").unwrap_or_default();
    let mut theme = None;
    if let Ok(text) = fs::read_to_string(format!("{home}/.config/kdeglobals")) {
        let mut in_icons = false;
        for line in text.lines() {
            let line = line.trim();
            if line.starts_with('[') {
                in_icons = line == "[Icons]";
            } else if in_icons {
                if let Some(v) = line.strip_prefix("Theme=") {
                    theme = Some(v.to_string());
                }
            }
        }
    }
    let mut out: Vec<String> = Vec::new();
    let mut queue: Vec<String> = theme.into_iter().collect();
    while let Some(t) = queue.pop() {
        if out.contains(&t) || t == "hicolor" || out.len() > 6 {
            continue;
        }
        out.push(t.clone());
        for base in bases {
            let icons = if base.ends_with(".icons") { base.clone() } else { base.join("icons") };
            if let Ok(idx) = fs::read_to_string(icons.join(&t).join("index.theme")) {
                if let Some(line) = idx.lines().find(|l| l.starts_with("Inherits=")) {
                    for parent in line["Inherits=".len()..].split(',').rev() {
                        queue.push(parent.trim().to_string());
                    }
                }
                break;
            }
        }
    }
    out
}

/// Ruta del mejor icono para el valor `Icon=` de un .desktop.
fn find_icon(name: &str, bases: &[PathBuf]) -> Option<PathBuf> {
    if name.is_empty() {
        return None;
    }
    if name.starts_with('/') {
        let p = PathBuf::from(name);
        return p.is_file().then_some(p);
    }
    let mut candidates: Vec<PathBuf> = Vec::new();
    // Primero el tema del usuario (los mismos iconos que ve en su escritorio).
    for theme in user_themes(bases) {
        for base in bases {
            let icons = if base.ends_with(".icons") { base.clone() } else { base.join("icons") };
            let t = icons.join(&theme);
            for cat in ["apps", "places", "devices", "actions"] {
                candidates.push(t.join(format!("{cat}/scalable/{name}.svg")));
                candidates.push(t.join(format!("{cat}/48/{name}.svg")));
                candidates.push(t.join(format!("scalable/{cat}/{name}.svg")));
                candidates.push(t.join(format!("48x48/{cat}/{name}.png")));
                candidates.push(t.join(format!("{cat}/64/{name}.svg")));
            }
        }
    }
    for base in bases {
        let icons = if base.ends_with(".icons") { base.clone() } else { base.join("icons") };
        for size in [48, 64, 96, 128, 256, 512, 32] {
            candidates.push(icons.join(format!("hicolor/{size}x{size}/apps/{name}.png")));
        }
        candidates.push(icons.join(format!("hicolor/scalable/apps/{name}.svg")));
        for theme in ["breeze", "breeze-dark"] {
            for size in [48, 64, 32] {
                candidates.push(icons.join(format!("{theme}/apps/{size}/{name}.svg")));
            }
        }
        candidates.push(icons.join(format!("Adwaita/scalable/apps/{name}.svg")));
        candidates.push(base.join(format!("pixmaps/{name}.png")));
        candidates.push(base.join(format!("pixmaps/{name}.svg")));
    }
    candidates.into_iter().find(|p| p.is_file())
}

/// Rasteriza a ICON_SIZE² en BGRA premultiplicado.
fn rasterize(path: &Path) -> Option<Vec<u8>> {
    let data = fs::read(path).ok()?;
    let mut target = Pixmap::new(ICON_SIZE, ICON_SIZE)?;
    let size = ICON_SIZE as f32;
    if path.extension().and_then(|e| e.to_str()) == Some("svg") {
        let tree = usvg::Tree::from_data(&data, &usvg::Options::default()).ok()?;
        let s = tree.size();
        let scale = size / s.width().max(s.height()).max(1.0);
        let dx = (size - s.width() * scale) * 0.5;
        let dy = (size - s.height() * scale) * 0.5;
        resvg::render(&tree, Transform::from_row(scale, 0.0, 0.0, scale, dx, dy), &mut target.as_mut());
    } else {
        let src = Pixmap::decode_png(&data).ok()?;
        let scale = size / (src.width().max(src.height()) as f32).max(1.0);
        let dx = (size - src.width() as f32 * scale) * 0.5;
        let dy = (size - src.height() as f32 * scale) * 0.5;
        let paint = PixmapPaint { quality: FilterQuality::Bicubic, ..PixmapPaint::default() };
        target.draw_pixmap(0, 0, src.as_ref(), &paint, Transform::from_row(scale, 0.0, 0.0, scale, dx, dy), None);
    }
    // tiny-skia: RGBA premultiplicado -> BGRA premultiplicado.
    let mut out = target.take();
    for px in out.chunks_exact_mut(4) {
        px.swap(0, 2);
    }
    Some(out)
}

/// Rasteriza los iconos del catálogo, seguidos de `extras` (rutas o nombres del tema: icono del
/// menú de aplicaciones, "escritorio normal"...), y escribe el archivo (renombrado atómico).
pub fn write_file(generation: u32, apps: &[AppEntry], extras: &[String]) {
    let bases = icon_dirs();
    let pixels_per_icon = (ICON_SIZE * ICON_SIZE * 4) as usize;
    let names: Vec<&str> = apps.iter().map(|a| a.icon.as_str()).chain(extras.iter().map(String::as_str)).collect();
    let total = names.len();
    let mut flags = vec![0u8; total];
    let mut pixels = vec![0u8; total * pixels_per_icon];
    let mut found = 0;
    for (i, icon) in names.iter().enumerate() {
        let Some(path) = find_icon(icon, &bases) else { continue };
        if let Some(px) = rasterize(&path) {
            pixels[i * pixels_per_icon..(i + 1) * pixels_per_icon].copy_from_slice(&px);
            flags[i] = 1;
            found += 1;
        }
    }
    let mut buf = Vec::with_capacity(16 + flags.len() + pixels.len());
    buf.extend_from_slice(b"GTIC");
    buf.extend_from_slice(&generation.to_le_bytes());
    buf.extend_from_slice(&(total as u32).to_le_bytes());
    buf.extend_from_slice(&ICON_SIZE.to_le_bytes());
    buf.extend_from_slice(&flags);
    buf.extend_from_slice(&pixels);
    let tmp = format!("{ICONS_PATH}.tmp");
    let result = fs::File::create(&tmp).and_then(|mut f| f.write_all(&buf)).and_then(|_| fs::rename(&tmp, ICONS_PATH));
    match result {
        Ok(()) => info!(found, total, "iconos del catálogo escritos"),
        Err(err) => warn!(%err, "no se pudieron escribir los iconos"),
    }
}

pub fn remove_file() {
    let _ = fs::remove_file(ICONS_PATH);
}
