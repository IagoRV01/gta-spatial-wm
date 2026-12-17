//! Región de memoria compartida `/dev/shm/gta_wayland_ipc`.
//!
//! ESTE ARCHIVO ES EL CONTRATO BINARIO CON `spatial-wayland-asi/include/gta_wayland_ipc.h`.
//! Cada offset está comprobado en tiempo de compilación aquí (`offset_of!`) y en C++
//! (`static_assert(offsetof(...))`). Si cambias algo, cambia ambos lados e incrementa
//! `IPC_VERSION`.
//!
//! Mapa de memoria (little-endian, todos los campos alineados de forma natural, de modo
//! que `#[repr(C)]` y `#pragma pack(push, 1)` producen exactamente los mismos offsets):
//!
//! ```text
//! 0x00000000  IpcHeader                    256 B
//! 0x00001000  IpcSlot[8]                   8 x 512 B
//! 0x00002000  IpcRingHeader                128 B   (head @+0, tail @+64: líneas de caché separadas)
//! 0x00002080  IpcEvent[1024]               1024 x 32 B
//! 0x00010000  Buffers de píxeles           8 slots x 3 buffers x 8_298_496 B
//!             cada buffer = IpcFrameHeader (64 B) + píxeles BGRA8888 premultiplicados
//! total       199_229_440 B
//! ```
//!
//! Sincronización de píxeles: triple buffer lock-free por slot.
//!   * El compositor (productor) es dueño exclusivo de `producer_back`.
//!   * GTA (consumidor) es dueño exclusivo de `consumer_front`.
//!   * `tb_middle` = índice del buffer intermedio | `TB_NEW_FRAME`.
//!   * Publicar: `old = swap(tb_middle, back | NEW)`; `back = old & 3`.
//!   * Consumir: si `tb_middle & NEW`: `old = swap(tb_middle, front)`; `front = old & 3`.
//!
//! Ningún buffer es escrito y leído a la vez => sin tearing y sin bloqueos.
//!
//! Eventos de entrada: cola SPSC lock-free (GTA produce, compositor consume).

use std::cell::UnsafeCell;
use std::fs::OpenOptions;
use std::io;
use std::mem::{offset_of, size_of};
use std::os::unix::fs::OpenOptionsExt;
use std::ptr;
use std::sync::atomic::{fence, AtomicU32, AtomicU64, Ordering};
use std::time::{Instant, SystemTime, UNIX_EPOCH};

use memmap2::MmapMut;

pub const SHM_PATH: &str = "/dev/shm/gta_wayland_ipc";

pub const IPC_MAGIC: u32 = 0x4C57_5447; // bytes "GTWL"
pub const IPC_VERSION: u32 = 1;

pub const MAX_SLOTS: usize = 8;
pub const BUFFERS_PER_SLOT: usize = 3;
pub const MAX_WIDTH: u32 = 1920;
pub const MAX_HEIGHT: u32 = 1080;

pub const HEADER_SIZE: usize = 256;
pub const SLOT_TABLE_OFFSET: usize = 0x1000;
pub const SLOT_SIZE: usize = 512;
pub const EVENT_RING_OFFSET: usize = 0x2000;
pub const EVENT_RING_HEADER_SIZE: usize = 128;
pub const EVENT_RING_CAPACITY: u32 = 1024;
pub const EVENT_SIZE: usize = 32;
pub const PIXEL_AREA_OFFSET: usize = 0x10000;
pub const FRAME_HEADER_SIZE: usize = 64;
pub const PIXEL_BUFFER_STRIDE: usize = 8_298_496;
pub const TOTAL_SIZE: usize = PIXEL_AREA_OFFSET + MAX_SLOTS * BUFFERS_PER_SLOT * PIXEL_BUFFER_STRIDE;

// Catálogo de aplicaciones para el menú Inicio de GTA (hueco libre entre la cola y los píxeles).
// Cabecera de 64 B: seq (seqlock: impar = escribiendo; par = generación) y count; después
// `count` nombres UTF-8 de APP_NAME_SIZE bytes terminados en 0. El índice es el de SPAWN_APP.
pub const APP_TABLE_OFFSET: usize = 0xB000;
pub const APP_TABLE_HEADER_SIZE: usize = 64;
pub const APP_NAME_SIZE: usize = 96;
pub const MAX_APPS: usize = crate::apps::MAX_APPS;

// Triple buffer
pub const TB_INDEX_MASK: u32 = 0x3;
pub const TB_NEW_FRAME: u32 = 0x4;

// IpcSlot::state
pub const SLOT_FREE: u32 = 0;
pub const SLOT_PENDING: u32 = 1; // ventana asignada, aún sin contenido
pub const SLOT_MAPPED: u32 = 2; // hay al menos un frame publicado

// IpcSlot::flags
pub const SLOT_FLAG_FOCUSED: u32 = 1 << 0;
pub const SLOT_FLAG_MAXIMIZED: u32 = 1 << 1;

// IpcFrameHeader
pub const FRAME_FORMAT_BGRA8888_PREMULT: u32 = 0;
pub const FRAME_FLAG_OPAQUE: u32 = 1 << 0;

pub const NO_SLOT: u32 = 0xFFFF_FFFF;

// IpcEvent::kind
pub const EV_POINTER_MOTION: u32 = 1; // x = u [0,1], y = v [0,1]
pub const EV_POINTER_BUTTON: u32 = 2; // code = BTN_* de Linux, value = 1 pulsado / 0 soltado
pub const EV_POINTER_AXIS: u32 = 3; // code = 0 vertical / 1 horizontal, delta = pasos (+ abajo/derecha)
pub const EV_KEY: u32 = 4; // code = scancode | EXT<<8 | VK<<16, value = 1/0
pub const EV_FOCUS: u32 = 5; // slot = ventana o NO_SLOT
pub const EV_SPAWN: u32 = 6; // code = SPAWN_TERMINAL
pub const EV_CLOSE: u32 = 7; // slot
pub const EV_RESIZE: u32 = 8; // slot, code = ancho px, value = alto px
pub const EV_POINTER_LEAVE: u32 = 9;
pub const EV_TRAY: u32 = 10; // code = acción de la bandeja (tray::TRAY_*)

pub const SPAWN_TERMINAL: u32 = 0;
/// EV_SPAWN con code = SPAWN_APP: value = índice en el catálogo, slot = su generación (seq).
pub const SPAWN_APP: u32 = 1;
/// EV_SPAWN con code = SPAWN_SWITCH_DESKTOP: ir al escritorio normal (minimizar GTA).
pub const SPAWN_SWITCH_DESKTOP: u32 = 2;

pub const KEY_SCANCODE_MASK: u32 = 0xFF;
pub const KEY_EXTENDED_FLAG: u32 = 0x100;
pub const KEY_VK_SHIFT: u32 = 16;

#[repr(C)]
pub struct IpcHeader {
    pub magic: AtomicU32,
    pub version: AtomicU32,
    pub header_size: AtomicU32,
    pub max_slots: AtomicU32,
    pub buffers_per_slot: AtomicU32,
    pub max_width: AtomicU32,
    pub max_height: AtomicU32,
    pub slot_size: AtomicU32,
    pub slot_table_offset: AtomicU64,
    pub event_ring_offset: AtomicU64,
    pub pixel_area_offset: AtomicU64,
    pub pixel_buffer_stride: AtomicU64,
    pub total_size: AtomicU64,
    pub event_ring_capacity: AtomicU32,
    pub event_size: AtomicU32,
    /// Cambia en cada arranque del compositor: GTA debe re-sincronizarse si cambia.
    pub compositor_session: AtomicU64,
    /// ms desde el arranque del compositor; avanza en cada tick.
    pub compositor_heartbeat: AtomicU64,
    /// Escrito por GTA en cada frame (GetTickCount64).
    pub client_heartbeat: AtomicU64,
    pub compositor_pid: AtomicU32,
    /// Slot con foco de teclado según el compositor (NO_SLOT si ninguno).
    pub focused_slot: AtomicU32,
    /// 1 si el compositor considera que GTA está vivo.
    pub client_attached: AtomicU32,
    pub reserved0: AtomicU32,
    /// Área de trabajo del escritorio plano de GTA (back buffer menos barra de tareas):
    /// tamaño de las ventanas maximizadas. 0 = desconocida. Escrita por GTA.
    pub work_width: AtomicU32,
    pub work_height: AtomicU32,
    pub reserved: [u8; 128],
}

#[repr(C)]
pub struct IpcSlot {
    pub state: AtomicU32,
    pub generation: AtomicU32,
    pub tb_middle: AtomicU32,
    pub producer_back: AtomicU32,
    pub consumer_front: AtomicU32,
    /// Seqlock para title/app_id/width/height/flags: impar = escribiendo.
    pub meta_seq: AtomicU32,
    pub width: AtomicU32,
    pub height: AtomicU32,
    pub flags: AtomicU32,
    pub published_frames: AtomicU32,
    pub last_publish_ms: AtomicU64,
    pub title: UnsafeCell<[u8; 256]>,
    pub app_id: UnsafeCell<[u8; 128]>,
    // --- Bloque de colocación: escrito SOLO por GTA, sobrevive a reinicios de GTA ---
    pub placement_generation: AtomicU32,
    pub placement_flags: AtomicU32,
    pub pos: [AtomicU32; 3], // f32 bits
    pub yaw_deg: AtomicU32,
    pub pitch_deg: AtomicU32,
    pub width_m: AtomicU32,
    pub local_offset: [AtomicU32; 3],
    pub local_yaw_deg: AtomicU32,
    pub anchor_entity: AtomicU32,
    // --- Peticiones del cliente (contadores escritos SOLO por el compositor) ---
    /// xdg_toplevel.move: el cliente pide arrastrar la ventana (barra de título).
    pub move_serial: AtomicU32,
    /// xdg_toplevel.resize: el cliente pide redimensionar desde `resize_edges`.
    pub resize_serial: AtomicU32,
    pub resize_edges: AtomicU32,
    /// xdg_toplevel.set_minimized.
    pub minimize_serial: AtomicU32,
    /// Índice en el catálogo de aplicaciones de esta ventana (por su app_id), NO_SLOT si no.
    pub app_index: AtomicU32,
    pub reserved: [u8; 8],
}

#[repr(C)]
pub struct IpcFrameHeader {
    pub width: u32,
    pub height: u32,
    pub stride: u32,
    pub format: u32,
    pub frame_seq: u64,
    pub flags: u32,
    pub reserved: [u8; 36],
}

#[repr(C)]
pub struct IpcRingHeader {
    pub head: AtomicU32,
    pub pad0: [u8; 60],
    pub tail: AtomicU32,
    pub pad1: [u8; 60],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct IpcEvent {
    pub kind: u32,
    pub slot: u32,
    pub x: f32,
    pub y: f32,
    pub code: u32,
    pub value: i32,
    pub delta: f32,
    pub time_ms: u32,
}

// ---------------------------------------------------------------------------------------
// Verificación byte a byte del layout (debe coincidir con los static_assert de C++).
// ---------------------------------------------------------------------------------------
const _: () = {
    assert!(size_of::<IpcHeader>() == HEADER_SIZE);
    assert!(EVENT_RING_OFFSET + EVENT_RING_HEADER_SIZE + EVENT_RING_CAPACITY as usize * EVENT_SIZE <= APP_TABLE_OFFSET);
    assert!(APP_TABLE_OFFSET + APP_TABLE_HEADER_SIZE + MAX_APPS * APP_NAME_SIZE <= PIXEL_AREA_OFFSET);
    assert!(offset_of!(IpcHeader, magic) == 0);
    assert!(offset_of!(IpcHeader, version) == 4);
    assert!(offset_of!(IpcHeader, header_size) == 8);
    assert!(offset_of!(IpcHeader, max_slots) == 12);
    assert!(offset_of!(IpcHeader, buffers_per_slot) == 16);
    assert!(offset_of!(IpcHeader, max_width) == 20);
    assert!(offset_of!(IpcHeader, max_height) == 24);
    assert!(offset_of!(IpcHeader, slot_size) == 28);
    assert!(offset_of!(IpcHeader, slot_table_offset) == 32);
    assert!(offset_of!(IpcHeader, event_ring_offset) == 40);
    assert!(offset_of!(IpcHeader, pixel_area_offset) == 48);
    assert!(offset_of!(IpcHeader, pixel_buffer_stride) == 56);
    assert!(offset_of!(IpcHeader, total_size) == 64);
    assert!(offset_of!(IpcHeader, event_ring_capacity) == 72);
    assert!(offset_of!(IpcHeader, event_size) == 76);
    assert!(offset_of!(IpcHeader, compositor_session) == 80);
    assert!(offset_of!(IpcHeader, compositor_heartbeat) == 88);
    assert!(offset_of!(IpcHeader, client_heartbeat) == 96);
    assert!(offset_of!(IpcHeader, compositor_pid) == 104);
    assert!(offset_of!(IpcHeader, focused_slot) == 108);
    assert!(offset_of!(IpcHeader, client_attached) == 112);
    assert!(offset_of!(IpcHeader, reserved0) == 116);
    assert!(offset_of!(IpcHeader, work_width) == 120);
    assert!(offset_of!(IpcHeader, work_height) == 124);
    assert!(offset_of!(IpcHeader, reserved) == 128);

    assert!(size_of::<IpcSlot>() == SLOT_SIZE);
    assert!(offset_of!(IpcSlot, state) == 0);
    assert!(offset_of!(IpcSlot, generation) == 4);
    assert!(offset_of!(IpcSlot, tb_middle) == 8);
    assert!(offset_of!(IpcSlot, producer_back) == 12);
    assert!(offset_of!(IpcSlot, consumer_front) == 16);
    assert!(offset_of!(IpcSlot, meta_seq) == 20);
    assert!(offset_of!(IpcSlot, width) == 24);
    assert!(offset_of!(IpcSlot, height) == 28);
    assert!(offset_of!(IpcSlot, flags) == 32);
    assert!(offset_of!(IpcSlot, published_frames) == 36);
    assert!(offset_of!(IpcSlot, last_publish_ms) == 40);
    assert!(offset_of!(IpcSlot, title) == 48);
    assert!(offset_of!(IpcSlot, app_id) == 304);
    assert!(offset_of!(IpcSlot, placement_generation) == 432);
    assert!(offset_of!(IpcSlot, placement_flags) == 436);
    assert!(offset_of!(IpcSlot, pos) == 440);
    assert!(offset_of!(IpcSlot, yaw_deg) == 452);
    assert!(offset_of!(IpcSlot, pitch_deg) == 456);
    assert!(offset_of!(IpcSlot, width_m) == 460);
    assert!(offset_of!(IpcSlot, local_offset) == 464);
    assert!(offset_of!(IpcSlot, local_yaw_deg) == 476);
    assert!(offset_of!(IpcSlot, anchor_entity) == 480);
    assert!(offset_of!(IpcSlot, move_serial) == 484);
    assert!(offset_of!(IpcSlot, resize_serial) == 488);
    assert!(offset_of!(IpcSlot, resize_edges) == 492);
    assert!(offset_of!(IpcSlot, minimize_serial) == 496);
    assert!(offset_of!(IpcSlot, app_index) == 500);
    assert!(offset_of!(IpcSlot, reserved) == 504);

    assert!(size_of::<IpcFrameHeader>() == FRAME_HEADER_SIZE);
    assert!(offset_of!(IpcFrameHeader, width) == 0);
    assert!(offset_of!(IpcFrameHeader, height) == 4);
    assert!(offset_of!(IpcFrameHeader, stride) == 8);
    assert!(offset_of!(IpcFrameHeader, format) == 12);
    assert!(offset_of!(IpcFrameHeader, frame_seq) == 16);
    assert!(offset_of!(IpcFrameHeader, flags) == 24);
    assert!(offset_of!(IpcFrameHeader, reserved) == 28);

    assert!(size_of::<IpcRingHeader>() == EVENT_RING_HEADER_SIZE);
    assert!(offset_of!(IpcRingHeader, head) == 0);
    assert!(offset_of!(IpcRingHeader, tail) == 64);

    assert!(size_of::<IpcEvent>() == EVENT_SIZE);
    assert!(offset_of!(IpcEvent, kind) == 0);
    assert!(offset_of!(IpcEvent, slot) == 4);
    assert!(offset_of!(IpcEvent, x) == 8);
    assert!(offset_of!(IpcEvent, y) == 12);
    assert!(offset_of!(IpcEvent, code) == 16);
    assert!(offset_of!(IpcEvent, value) == 20);
    assert!(offset_of!(IpcEvent, delta) == 24);
    assert!(offset_of!(IpcEvent, time_ms) == 28);

    assert!(SLOT_TABLE_OFFSET >= HEADER_SIZE);
    assert!(SLOT_TABLE_OFFSET + MAX_SLOTS * SLOT_SIZE <= EVENT_RING_OFFSET);
    assert!(
        EVENT_RING_OFFSET + EVENT_RING_HEADER_SIZE + EVENT_RING_CAPACITY as usize * EVENT_SIZE
            <= PIXEL_AREA_OFFSET
    );
    assert!(EVENT_RING_CAPACITY.is_power_of_two());
    assert!(PIXEL_BUFFER_STRIDE % 4096 == 0);
    assert!(PIXEL_BUFFER_STRIDE >= FRAME_HEADER_SIZE + (MAX_WIDTH * MAX_HEIGHT * 4) as usize);
    assert!(TOTAL_SIZE == 199_229_440);
};

/// Mapeo vivo de la región compartida, propiedad del compositor.
pub struct IpcRegion {
    _mmap: MmapMut,
    base: *mut u8,
    start: Instant,
    frame_seq: [u64; MAX_SLOTS],
}

impl IpcRegion {
    /// Crea (o reutiliza el mismo inodo de) `/dev/shm/gta_wayland_ipc` y lo inicializa.
    ///
    /// No se hace `unlink`: si GTA sigue mapeando el archivo de una sesión anterior del
    /// compositor, verá el nuevo `compositor_session` sobre el mismo inodo y se resincroniza.
    pub fn create() -> io::Result<Self> {
        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .create(true)
            .truncate(false)
            .mode(0o666)
            .open(SHM_PATH)?;
        file.set_len(TOTAL_SIZE as u64)?;
        // SAFETY: el archivo tiene exactamente TOTAL_SIZE bytes y vive mientras el mmap.
        let mut mmap = unsafe { MmapMut::map_mut(&file)? };
        let base = mmap.as_mut_ptr();
        let mut region = IpcRegion {
            _mmap: mmap,
            base,
            start: Instant::now(),
            frame_seq: [0; MAX_SLOTS],
        };
        region.initialize();
        Ok(region)
    }

    fn initialize(&mut self) {
        let session = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map(|d| d.as_nanos() as u64)
            .unwrap_or(1)
            | 1;

        let h = self.header();
        // Invalida primero: GTA ignora la región mientras magic != IPC_MAGIC.
        h.magic.store(0, Ordering::SeqCst);
        fence(Ordering::SeqCst);

        // SAFETY: rangos dentro del mapeo; nadie más escribe estas zonas durante la init
        // (GTA no toca nada mientras magic == 0).
        unsafe {
            ptr::write_bytes(self.base.add(4), 0, HEADER_SIZE - 4);
            ptr::write_bytes(self.base.add(SLOT_TABLE_OFFSET), 0, MAX_SLOTS * SLOT_SIZE);
            ptr::write_bytes(self.base.add(EVENT_RING_OFFSET), 0, EVENT_RING_HEADER_SIZE);
            ptr::write_bytes(self.base.add(APP_TABLE_OFFSET), 0, APP_TABLE_HEADER_SIZE);
        }

        let h = self.header();
        h.version.store(IPC_VERSION, Ordering::Relaxed);
        h.header_size.store(HEADER_SIZE as u32, Ordering::Relaxed);
        h.max_slots.store(MAX_SLOTS as u32, Ordering::Relaxed);
        h.buffers_per_slot.store(BUFFERS_PER_SLOT as u32, Ordering::Relaxed);
        h.max_width.store(MAX_WIDTH, Ordering::Relaxed);
        h.max_height.store(MAX_HEIGHT, Ordering::Relaxed);
        h.slot_size.store(SLOT_SIZE as u32, Ordering::Relaxed);
        h.slot_table_offset.store(SLOT_TABLE_OFFSET as u64, Ordering::Relaxed);
        h.event_ring_offset.store(EVENT_RING_OFFSET as u64, Ordering::Relaxed);
        h.pixel_area_offset.store(PIXEL_AREA_OFFSET as u64, Ordering::Relaxed);
        h.pixel_buffer_stride.store(PIXEL_BUFFER_STRIDE as u64, Ordering::Relaxed);
        h.total_size.store(TOTAL_SIZE as u64, Ordering::Relaxed);
        h.event_ring_capacity.store(EVENT_RING_CAPACITY, Ordering::Relaxed);
        h.event_size.store(EVENT_SIZE as u32, Ordering::Relaxed);
        h.compositor_session.store(session, Ordering::Relaxed);
        h.compositor_heartbeat.store(0, Ordering::Relaxed);
        h.client_heartbeat.store(0, Ordering::Relaxed);
        h.compositor_pid.store(std::process::id(), Ordering::Relaxed);
        h.focused_slot.store(NO_SLOT, Ordering::Relaxed);
        h.client_attached.store(0, Ordering::Relaxed);

        for i in 0..MAX_SLOTS {
            let s = self.slot(i);
            s.state.store(SLOT_FREE, Ordering::Relaxed);
            s.producer_back.store(0, Ordering::Relaxed);
            s.tb_middle.store(1, Ordering::Relaxed);
            s.consumer_front.store(2, Ordering::Relaxed);
            for b in 0..BUFFERS_PER_SLOT {
                // SAFETY: cabecera de frame dentro del mapeo.
                unsafe {
                    ptr::write_bytes(self.buffer_ptr(i, b), 0, FRAME_HEADER_SIZE);
                }
            }
        }

        fence(Ordering::SeqCst);
        self.header().magic.store(IPC_MAGIC, Ordering::Release);
    }

    #[inline]
    pub fn header(&self) -> &IpcHeader {
        // SAFETY: offset 0, tamaño y alineación verificados; los campos son atómicos.
        unsafe { &*(self.base as *const IpcHeader) }
    }

    #[inline]
    pub fn slot(&self, index: usize) -> &IpcSlot {
        assert!(index < MAX_SLOTS);
        // SAFETY: dentro de la tabla de slots; alineado a 512.
        unsafe { &*(self.base.add(SLOT_TABLE_OFFSET + index * SLOT_SIZE) as *const IpcSlot) }
    }

    #[inline]
    fn ring(&self) -> &IpcRingHeader {
        // SAFETY: cabecera de la cola dentro del mapeo, alineada a 4096.
        unsafe { &*(self.base.add(EVENT_RING_OFFSET) as *const IpcRingHeader) }
    }

    #[inline]
    fn buffer_ptr(&self, slot: usize, buffer: usize) -> *mut u8 {
        debug_assert!(slot < MAX_SLOTS && buffer < BUFFERS_PER_SLOT);
        // SAFETY: aritmética dentro de TOTAL_SIZE (verificado en const).
        unsafe {
            self.base
                .add(PIXEL_AREA_OFFSET + (slot * BUFFERS_PER_SLOT + buffer) * PIXEL_BUFFER_STRIDE)
        }
    }

    pub fn now_ms(&self) -> u64 {
        self.start.elapsed().as_millis() as u64
    }

    /// Latido del compositor; GTA lo usa para saber si el compositor sigue vivo.
    pub fn heartbeat(&self) {
        self.header()
            .compositor_heartbeat
            .store(self.now_ms(), Ordering::Release);
    }

    pub fn client_heartbeat(&self) -> u64 {
        self.header().client_heartbeat.load(Ordering::Acquire)
    }

    pub fn set_client_attached(&self, attached: bool) {
        self.header()
            .client_attached
            .store(attached as u32, Ordering::Release);
    }

    pub fn set_focused_slot(&self, slot: Option<usize>) {
        let value = slot.map(|s| s as u32).unwrap_or(NO_SLOT);
        self.header().focused_slot.store(value, Ordering::Release);
        for i in 0..MAX_SLOTS {
            let s = self.slot(i);
            if Some(i) == slot {
                s.flags.fetch_or(SLOT_FLAG_FOCUSED, Ordering::AcqRel);
            } else {
                s.flags.fetch_and(!SLOT_FLAG_FOCUSED, Ordering::AcqRel);
            }
        }
    }

    /// Petición xdg_toplevel.move del cliente (arrastrar la barra de título): GTA mueve la
    /// ventana en su escritorio plano mientras el botón siga pulsado.
    pub fn request_move(&self, index: usize) {
        self.slot(index).move_serial.fetch_add(1, Ordering::AcqRel);
    }

    /// Petición xdg_toplevel.resize desde `edges` (valores de xdg_toplevel.resize_edge).
    pub fn request_resize(&self, index: usize, edges: u32) {
        let s = self.slot(index);
        s.resize_edges.store(edges, Ordering::Relaxed);
        s.resize_serial.fetch_add(1, Ordering::AcqRel);
    }

    /// Petición xdg_toplevel.set_minimized: GTA la oculta en su barra de tareas.
    pub fn request_minimize(&self, index: usize) {
        self.slot(index).minimize_serial.fetch_add(1, Ordering::AcqRel);
    }

    /// Área de trabajo del escritorio plano publicada por GTA (None si aún no la conoce).
    pub fn work_area(&self) -> Option<(i32, i32)> {
        let h = self.header();
        let w = h.work_width.load(Ordering::Acquire);
        let ht = h.work_height.load(Ordering::Acquire);
        if w < 320 || ht < 200 {
            return None;
        }
        Some((w.min(MAX_WIDTH as u32) as i32, ht.min(MAX_HEIGHT as u32) as i32))
    }

    /// Publica el catálogo de aplicaciones (bajo seqlock). Devuelve su generación.
    pub fn write_app_table(&self, names: &[String]) -> u32 {
        // SAFETY: cabecera y nombres dentro del hueco APP_TABLE (comprobado en const); GTA
        // solo lee y reintenta si la secuencia es impar o cambia mientras lee.
        let seq = unsafe { &*(self.base.add(APP_TABLE_OFFSET) as *const AtomicU32) };
        let count = unsafe { &*(self.base.add(APP_TABLE_OFFSET + 4) as *const AtomicU32) };
        let start = seq.load(Ordering::Relaxed) | 1;
        seq.store(start, Ordering::Relaxed);
        fence(Ordering::Release);
        let n = names.len().min(MAX_APPS);
        for (i, name) in names.iter().take(n).enumerate() {
            let mut bytes = [0u8; APP_NAME_SIZE];
            // Recorta en un límite de carácter para no partir UTF-8.
            let mut end = name.len().min(APP_NAME_SIZE - 1);
            while !name.is_char_boundary(end) {
                end -= 1;
            }
            bytes[..end].copy_from_slice(&name.as_bytes()[..end]);
            unsafe {
                ptr::copy_nonoverlapping(
                    bytes.as_ptr(),
                    self.base.add(APP_TABLE_OFFSET + APP_TABLE_HEADER_SIZE + i * APP_NAME_SIZE),
                    APP_NAME_SIZE,
                );
            }
        }
        count.store(n as u32, Ordering::Relaxed);
        fence(Ordering::Release);
        let generation = start.wrapping_add(1);
        seq.store(generation, Ordering::Release);
        generation
    }

    pub fn set_slot_app(&self, index: usize, app: Option<usize>) {
        let v = app.map(|a| a as u32).unwrap_or(NO_SLOT);
        self.slot(index).app_index.store(v, Ordering::Release);
    }

    /// Asigna el slot a una ventana nueva: incrementa la generación para que GTA
    /// descarte la colocación/textura anterior.
    pub fn slot_assign(&self, index: usize) {
        let s = self.slot(index);
        self.write_meta(index, "", "", 0, 0, 0);
        s.published_frames.store(0, Ordering::Relaxed);
        s.generation.fetch_add(1, Ordering::AcqRel);
        s.state.store(SLOT_PENDING, Ordering::Release);
    }

    pub fn slot_set_state(&self, index: usize, state: u32) {
        self.slot(index).state.store(state, Ordering::Release);
    }

    pub fn slot_free(&self, index: usize) {
        let s = self.slot(index);
        s.state.store(SLOT_FREE, Ordering::Release);
        self.write_meta(index, "", "", 0, 0, 0);
    }

    /// Escribe metadatos bajo seqlock (GTA reintenta si lee una secuencia impar o cambiante).
    pub fn write_meta(&self, index: usize, title: &str, app_id: &str, width: u32, height: u32, extra_flags: u32) {
        let s = self.slot(index);
        // El compositor es el único escritor: la secuencia siempre es par fuera de esta función.
        let seq = s.meta_seq.load(Ordering::Relaxed) & !1;
        s.meta_seq.store(seq.wrapping_add(1), Ordering::Relaxed);
        fence(Ordering::Release);
        // SAFETY: arrays de bytes dentro del slot; el único escritor es este proceso.
        unsafe {
            write_cstr(&mut *s.title.get(), title);
            write_cstr(&mut *s.app_id.get(), app_id);
        }
        s.width.store(width, Ordering::Relaxed);
        s.height.store(height, Ordering::Relaxed);
        let focused = s.flags.load(Ordering::Relaxed) & SLOT_FLAG_FOCUSED;
        s.flags.store(focused | (extra_flags & !SLOT_FLAG_FOCUSED), Ordering::Relaxed);
        fence(Ordering::Release);
        s.meta_seq.store(seq.wrapping_add(2), Ordering::Release);
    }

    /// Devuelve el buffer trasero (propiedad exclusiva del productor) listo para escribir
    /// `width * height` píxeles BGRA con stride `width * 4`.
    pub fn back_pixels(&mut self, slot: usize, width: u32, height: u32) -> &mut [u8] {
        let width = width.clamp(1, MAX_WIDTH) as usize;
        let height = height.clamp(1, MAX_HEIGHT) as usize;
        let back = (self.slot(slot).producer_back.load(Ordering::Relaxed) & TB_INDEX_MASK) as usize;
        let back = back.min(BUFFERS_PER_SLOT - 1);
        let base = self.buffer_ptr(slot, back);
        // SAFETY: el buffer `back` no lo lee GTA (protocolo de triple buffer) y el tamaño
        // cabe en PIXEL_BUFFER_STRIDE - FRAME_HEADER_SIZE.
        unsafe { std::slice::from_raw_parts_mut(base.add(FRAME_HEADER_SIZE), width * height * 4) }
    }

    /// Publica el buffer trasero como frame más reciente.
    pub fn publish(&mut self, slot: usize, width: u32, height: u32, opaque: bool) {
        let width = width.clamp(1, MAX_WIDTH);
        let height = height.clamp(1, MAX_HEIGHT);
        self.frame_seq[slot] = self.frame_seq[slot].wrapping_add(1);
        let seq = self.frame_seq[slot];
        let now = self.now_ms();
        let s = self.slot(slot);
        let back = s.producer_back.load(Ordering::Relaxed) & TB_INDEX_MASK;
        let hdr = self.buffer_ptr(slot, back as usize) as *mut IpcFrameHeader;
        // SAFETY: cabecera del buffer trasero, propiedad exclusiva del productor.
        unsafe {
            ptr::write_volatile(
                hdr,
                IpcFrameHeader {
                    width,
                    height,
                    stride: width * 4,
                    format: FRAME_FORMAT_BGRA8888_PREMULT,
                    frame_seq: seq,
                    flags: if opaque { FRAME_FLAG_OPAQUE } else { 0 },
                    reserved: [0; 36],
                },
            );
        }
        let s = self.slot(slot);
        let old = s.tb_middle.swap(back | TB_NEW_FRAME, Ordering::AcqRel);
        s.producer_back.store(old & TB_INDEX_MASK, Ordering::Release);
        s.published_frames.fetch_add(1, Ordering::Relaxed);
        s.last_publish_ms.store(now, Ordering::Release);
    }

    /// Extrae un evento de la cola SPSC (GTA -> compositor).
    pub fn pop_event(&self) -> Option<IpcEvent> {
        let ring = self.ring();
        let head = ring.head.load(Ordering::Acquire);
        let tail = ring.tail.load(Ordering::Relaxed);
        if head == tail {
            return None;
        }
        if head.wrapping_sub(tail) > EVENT_RING_CAPACITY {
            // Índices incoherentes (p.ej. GTA reinició con un head antiguo): resincroniza.
            ring.tail.store(head, Ordering::Release);
            return None;
        }
        let index = (tail & (EVENT_RING_CAPACITY - 1)) as usize;
        // SAFETY: entrada dentro de la cola; el productor no la reescribe hasta que
        // avancemos `tail` (release posterior).
        let event = unsafe {
            ptr::read_volatile(
                self.base
                    .add(EVENT_RING_OFFSET + EVENT_RING_HEADER_SIZE + index * EVENT_SIZE)
                    as *const IpcEvent,
            )
        };
        ring.tail.store(tail.wrapping_add(1), Ordering::Release);
        Some(event)
    }
}

fn write_cstr(dst: &mut [u8], src: &str) {
    let max = dst.len() - 1;
    let mut len = src.len().min(max);
    // No cortar a mitad de un carácter UTF-8.
    while len > 0 && !src.is_char_boundary(len) {
        len -= 1;
    }
    dst[..len].copy_from_slice(&src.as_bytes()[..len]);
    dst[len..].fill(0);
}
