// gta_wayland_ipc.h — contrato binario con gta-wayland-compositor/src/ipc.rs
//
// Cada offset se comprueba aquí con static_assert y en Rust con offset_of!. Todos los
// campos están alineados de forma natural, así que #pragma pack(push, 1) no introduce
// diferencias respecto a #[repr(C)]: el pack solo garantiza que el compilador no meta
// relleno propio. Si cambias algo aquí, cambia ipc.rs e incrementa GTWL_IPC_VERSION.
//
// Mapa de memoria de /dev/shm/gta_wayland_ipc (Z:\dev\shm\gta_wayland_ipc bajo Wine):
//   0x00000000  GtwlHeader        256 B
//   0x00001000  GtwlSlot[8]       8 x 512 B
//   0x00002000  GtwlRingHeader    128 B (head @+0, tail @+64)
//   0x00002080  GtwlEvent[1024]   1024 x 32 B
//   0x00010000  buffers de píxeles: 8 slots x 3 buffers x 8 298 496 B
//               (GtwlFrameHeader de 64 B + píxeles BGRA8888 con alfa premultiplicado)
//   total       199 229 440 B
//
// Triple buffer (por slot): el compositor posee `producer_back`, GTA posee `consumer_front`.
//   Consumir: if (load(tb_middle) & NEW) { old = exchange(tb_middle, front); front = old & 3; }
// Cola de eventos: SPSC, GTA escribe `head`, el compositor escribe `tail`.
#pragma once

#include <cstddef>
#include <cstdint>

#define GTWL_SHM_WIN_PATH "Z:\\dev\\shm\\gta_wayland_ipc"

namespace gtwl {

constexpr uint32_t kMagic = 0x4C575447u;  // "GTWL"
constexpr uint32_t kVersion = 1;

constexpr uint32_t kMaxSlots = 8;
constexpr uint32_t kBuffersPerSlot = 3;
constexpr uint32_t kMaxWidth = 1920;
constexpr uint32_t kMaxHeight = 1080;

constexpr size_t kHeaderSize = 256;
constexpr size_t kSlotTableOffset = 0x1000;
constexpr size_t kSlotSize = 512;
constexpr size_t kEventRingOffset = 0x2000;
constexpr size_t kEventRingHeaderSize = 128;
constexpr uint32_t kEventRingCapacity = 1024;
constexpr size_t kEventSize = 32;
constexpr size_t kPixelAreaOffset = 0x10000;
constexpr size_t kFrameHeaderSize = 64;
constexpr size_t kPixelBufferStride = 8298496;
constexpr size_t kTotalSize = kPixelAreaOffset + kMaxSlots * kBuffersPerSlot * kPixelBufferStride;

// Catálogo de aplicaciones del compositor (menú Inicio): cabecera de 64 B con seq (seqlock,
// impar = escribiendo) y count, y después count nombres UTF-8 de kAppNameSize bytes.
constexpr size_t kAppTableOffset = 0xB000;
constexpr size_t kAppTableHeaderSize = 64;
constexpr size_t kAppNameSize = 96;
constexpr uint32_t kMaxApps = 160;

constexpr uint32_t kTbIndexMask = 0x3;
constexpr uint32_t kTbNewFrame = 0x4;

constexpr uint32_t kSlotFree = 0;
constexpr uint32_t kSlotPending = 1;
constexpr uint32_t kSlotMapped = 2;

constexpr uint32_t kSlotFlagFocused = 1u << 0;
constexpr uint32_t kSlotFlagMaximized = 1u << 1;

constexpr uint32_t kFrameFormatBgra8888Premult = 0;
constexpr uint32_t kFrameFlagOpaque = 1u << 0;

constexpr uint32_t kNoSlot = 0xFFFFFFFFu;

// kEvSpawn con code = kSpawnApp: value = índice del catálogo, slot = su generación (seq).
constexpr uint32_t kSpawnApp = 1;
// kEvSpawn con code = kSpawnSwitchDesktop: ir al escritorio normal (el compositor minimiza GTA).
constexpr uint32_t kSpawnSwitchDesktop = 2;

// Bordes de GtwlSlot::resize_edges (valores de xdg_toplevel.resize_edge).
constexpr uint32_t kEdgeTop = 1;
constexpr uint32_t kEdgeBottom = 2;
constexpr uint32_t kEdgeLeft = 4;
constexpr uint32_t kEdgeRight = 8;

constexpr uint32_t kEvPointerMotion = 1;  // x=u [0,1], y=v [0,1]
constexpr uint32_t kEvPointerButton = 2;  // code=BTN_* Linux, value=1/0
constexpr uint32_t kEvPointerAxis = 3;    // code=0 vertical/1 horizontal, delta=pasos (+abajo)
constexpr uint32_t kEvKey = 4;            // code=scancode | EXT<<8 | VK<<16, value=1/0
constexpr uint32_t kEvFocus = 5;          // slot o kNoSlot
constexpr uint32_t kEvSpawn = 6;          // code=kSpawnTerminal
constexpr uint32_t kEvClose = 7;          // slot
constexpr uint32_t kEvResize = 8;         // slot, code=ancho px, value=alto px
constexpr uint32_t kEvPointerLeave = 9;
constexpr uint32_t kEvTray = 10;           // code = acción de la bandeja
constexpr uint32_t kTrayVolumeUp = 1;
constexpr uint32_t kTrayVolumeDown = 2;
constexpr uint32_t kTrayMute = 3;
constexpr uint32_t kTrayBluetooth = 4;

constexpr uint32_t kSpawnTerminal = 0;

constexpr uint32_t kKeyScancodeMask = 0xFF;
constexpr uint32_t kKeyExtendedFlag = 0x100;
constexpr uint32_t kKeyVkShift = 16;

// Botones evdev
constexpr uint32_t kBtnLeft = 0x110;
constexpr uint32_t kBtnRight = 0x111;
constexpr uint32_t kBtnMiddle = 0x112;
constexpr uint32_t kBtnSide = 0x113;
constexpr uint32_t kBtnExtra = 0x114;

constexpr uint32_t kPlacementPlaced = 1u << 0;
constexpr uint32_t kPlacementAnchored = 1u << 1;

#pragma pack(push, 1)

struct GtwlHeader {
    uint32_t magic;                 // 0
    uint32_t version;               // 4
    uint32_t header_size;           // 8
    uint32_t max_slots;             // 12
    uint32_t buffers_per_slot;      // 16
    uint32_t max_width;             // 20
    uint32_t max_height;            // 24
    uint32_t slot_size;             // 28
    uint64_t slot_table_offset;     // 32
    uint64_t event_ring_offset;     // 40
    uint64_t pixel_area_offset;     // 48
    uint64_t pixel_buffer_stride;   // 56
    uint64_t total_size;            // 64
    uint32_t event_ring_capacity;   // 72
    uint32_t event_size;            // 76
    uint64_t compositor_session;    // 80  cambia en cada arranque del compositor
    uint64_t compositor_heartbeat;  // 88  ms, escrito por el compositor
    uint64_t client_heartbeat;      // 96  escrito por GTA cada frame
    uint32_t compositor_pid;        // 104
    uint32_t focused_slot;          // 108 foco de teclado según el compositor
    uint32_t client_attached;       // 112
    uint32_t reserved0;             // 116
    // Área de trabajo del escritorio plano (back buffer menos la barra de tareas), escrita por
    // GTA: el compositor la usa como tamaño de las ventanas maximizadas. 0 = desconocida.
    uint32_t work_width;            // 120
    uint32_t work_height;           // 124
    uint8_t reserved[128];          // 128
};

struct GtwlSlot {
    uint32_t state;              // 0   kSlotFree / kSlotPending / kSlotMapped
    uint32_t generation;         // 4   cambia al asignar una ventana nueva
    uint32_t tb_middle;          // 8   índice | kTbNewFrame
    uint32_t producer_back;      // 12  (espejo, solo lectura para GTA)
    uint32_t consumer_front;     // 16  escrito SOLO por GTA
    uint32_t meta_seq;           // 20  seqlock de title/app_id/width/height/flags
    uint32_t width;              // 24
    uint32_t height;             // 28
    uint32_t flags;              // 32
    uint32_t published_frames;   // 36
    uint64_t last_publish_ms;    // 40
    char title[256];             // 48
    char app_id[128];            // 304
    // --- colocación 3D, escrita SOLO por GTA (persiste entre reinicios del juego) ---
    uint32_t placement_generation;  // 432 == generation si es válida
    uint32_t placement_flags;       // 436 kPlacementPlaced | kPlacementAnchored
    float pos[3];                   // 440 mundo (o offset local si anclada)
    float yaw_deg;                  // 452
    float pitch_deg;                // 456
    float width_m;                  // 460
    float local_offset[3];          // 464
    float local_yaw_deg;            // 476
    uint32_t anchor_entity;         // 480
    // --- peticiones del cliente Wayland, escritas SOLO por el compositor (contadores) ---
    uint32_t move_serial;           // 484 xdg_toplevel.move (arrastrar la barra de título)
    uint32_t resize_serial;         // 488 xdg_toplevel.resize (arrastrar un borde)
    uint32_t resize_edges;          // 492 bordes de la última petición (kEdge*)
    uint32_t minimize_serial;       // 496 xdg_toplevel.set_minimized
    uint32_t app_index;             // 500 aplicación del catálogo (por app_id) o kNoSlot
    uint8_t reserved[8];            // 504
};

struct GtwlFrameHeader {
    uint32_t width;      // 0
    uint32_t height;     // 4
    uint32_t stride;     // 8
    uint32_t format;     // 12
    uint64_t frame_seq;  // 16
    uint32_t flags;      // 24
    uint8_t reserved[36];  // 28
};

struct GtwlRingHeader {
    uint32_t head;      // 0   escrito por GTA
    uint8_t pad0[60];
    uint32_t tail;      // 64  escrito por el compositor
    uint8_t pad1[60];
};

struct GtwlEvent {
    uint32_t type;     // 0
    uint32_t slot;     // 4
    float x;           // 8
    float y;           // 12
    uint32_t code;     // 16
    int32_t value;     // 20
    float delta;       // 24
    uint32_t time_ms;  // 28
};

#pragma pack(pop)

// ---- verificación byte a byte (espejo de los assert! de ipc.rs) ----
static_assert(sizeof(GtwlHeader) == kHeaderSize);
static_assert(offsetof(GtwlHeader, magic) == 0);
static_assert(offsetof(GtwlHeader, version) == 4);
static_assert(offsetof(GtwlHeader, header_size) == 8);
static_assert(offsetof(GtwlHeader, max_slots) == 12);
static_assert(offsetof(GtwlHeader, buffers_per_slot) == 16);
static_assert(offsetof(GtwlHeader, max_width) == 20);
static_assert(offsetof(GtwlHeader, max_height) == 24);
static_assert(offsetof(GtwlHeader, slot_size) == 28);
static_assert(offsetof(GtwlHeader, slot_table_offset) == 32);
static_assert(offsetof(GtwlHeader, event_ring_offset) == 40);
static_assert(offsetof(GtwlHeader, pixel_area_offset) == 48);
static_assert(offsetof(GtwlHeader, pixel_buffer_stride) == 56);
static_assert(offsetof(GtwlHeader, total_size) == 64);
static_assert(offsetof(GtwlHeader, event_ring_capacity) == 72);
static_assert(offsetof(GtwlHeader, event_size) == 76);
static_assert(offsetof(GtwlHeader, compositor_session) == 80);
static_assert(offsetof(GtwlHeader, compositor_heartbeat) == 88);
static_assert(offsetof(GtwlHeader, client_heartbeat) == 96);
static_assert(offsetof(GtwlHeader, compositor_pid) == 104);
static_assert(offsetof(GtwlHeader, focused_slot) == 108);
static_assert(offsetof(GtwlHeader, client_attached) == 112);
static_assert(offsetof(GtwlHeader, reserved0) == 116);
static_assert(offsetof(GtwlHeader, work_width) == 120);
static_assert(offsetof(GtwlHeader, work_height) == 124);
static_assert(offsetof(GtwlHeader, reserved) == 128);

static_assert(sizeof(GtwlSlot) == kSlotSize);
static_assert(offsetof(GtwlSlot, state) == 0);
static_assert(offsetof(GtwlSlot, generation) == 4);
static_assert(offsetof(GtwlSlot, tb_middle) == 8);
static_assert(offsetof(GtwlSlot, producer_back) == 12);
static_assert(offsetof(GtwlSlot, consumer_front) == 16);
static_assert(offsetof(GtwlSlot, meta_seq) == 20);
static_assert(offsetof(GtwlSlot, width) == 24);
static_assert(offsetof(GtwlSlot, height) == 28);
static_assert(offsetof(GtwlSlot, flags) == 32);
static_assert(offsetof(GtwlSlot, published_frames) == 36);
static_assert(offsetof(GtwlSlot, last_publish_ms) == 40);
static_assert(offsetof(GtwlSlot, title) == 48);
static_assert(offsetof(GtwlSlot, app_id) == 304);
static_assert(offsetof(GtwlSlot, placement_generation) == 432);
static_assert(offsetof(GtwlSlot, placement_flags) == 436);
static_assert(offsetof(GtwlSlot, pos) == 440);
static_assert(offsetof(GtwlSlot, yaw_deg) == 452);
static_assert(offsetof(GtwlSlot, pitch_deg) == 456);
static_assert(offsetof(GtwlSlot, width_m) == 460);
static_assert(offsetof(GtwlSlot, local_offset) == 464);
static_assert(offsetof(GtwlSlot, local_yaw_deg) == 476);
static_assert(offsetof(GtwlSlot, anchor_entity) == 480);
static_assert(offsetof(GtwlSlot, move_serial) == 484);
static_assert(offsetof(GtwlSlot, resize_serial) == 488);
static_assert(offsetof(GtwlSlot, resize_edges) == 492);
static_assert(offsetof(GtwlSlot, minimize_serial) == 496);
static_assert(offsetof(GtwlSlot, app_index) == 500);
static_assert(offsetof(GtwlSlot, reserved) == 504);

static_assert(sizeof(GtwlFrameHeader) == kFrameHeaderSize);
static_assert(offsetof(GtwlFrameHeader, width) == 0);
static_assert(offsetof(GtwlFrameHeader, height) == 4);
static_assert(offsetof(GtwlFrameHeader, stride) == 8);
static_assert(offsetof(GtwlFrameHeader, format) == 12);
static_assert(offsetof(GtwlFrameHeader, frame_seq) == 16);
static_assert(offsetof(GtwlFrameHeader, flags) == 24);
static_assert(offsetof(GtwlFrameHeader, reserved) == 28);

static_assert(sizeof(GtwlRingHeader) == kEventRingHeaderSize);
static_assert(offsetof(GtwlRingHeader, head) == 0);
static_assert(offsetof(GtwlRingHeader, tail) == 64);

static_assert(sizeof(GtwlEvent) == kEventSize);
static_assert(offsetof(GtwlEvent, type) == 0);
static_assert(offsetof(GtwlEvent, slot) == 4);
static_assert(offsetof(GtwlEvent, x) == 8);
static_assert(offsetof(GtwlEvent, y) == 12);
static_assert(offsetof(GtwlEvent, code) == 16);
static_assert(offsetof(GtwlEvent, value) == 20);
static_assert(offsetof(GtwlEvent, delta) == 24);
static_assert(offsetof(GtwlEvent, time_ms) == 28);

static_assert(kSlotTableOffset + kMaxSlots * kSlotSize <= kEventRingOffset);
static_assert(kEventRingOffset + kEventRingHeaderSize + kEventRingCapacity * kEventSize <= kPixelAreaOffset);
static_assert((kEventRingCapacity & (kEventRingCapacity - 1)) == 0);
static_assert(kEventRingOffset + kEventRingHeaderSize + kEventRingCapacity * kEventSize <= kAppTableOffset);
static_assert(kAppTableOffset + kAppTableHeaderSize + kMaxApps * kAppNameSize <= kPixelAreaOffset);
static_assert(kPixelBufferStride % 4096 == 0);
static_assert(kPixelBufferStride >= kFrameHeaderSize + size_t(kMaxWidth) * kMaxHeight * 4);
static_assert(kTotalSize == 199229440ull);

// ---- acceso atómico a campos de la región compartida (builtins GCC/MinGW) ----
// Los campos están alineados de forma natural dentro de un mapeo alineado a página,
// por lo que estas operaciones son atómicas aunque el struct esté empaquetado.
inline uint32_t load_acquire(const uint32_t* p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
inline uint64_t load_acquire(const uint64_t* p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
inline uint32_t load_relaxed(const uint32_t* p) { return __atomic_load_n(p, __ATOMIC_RELAXED); }
inline void store_release(uint32_t* p, uint32_t v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }
inline void store_release(uint64_t* p, uint64_t v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }
inline uint32_t exchange_acq_rel(uint32_t* p, uint32_t v) { return __atomic_exchange_n(p, v, __ATOMIC_ACQ_REL); }
inline void fence_acquire() { __atomic_thread_fence(__ATOMIC_ACQUIRE); }
inline void fence_release() { __atomic_thread_fence(__ATOMIC_RELEASE); }

inline GtwlHeader* header(uint8_t* base) { return reinterpret_cast<GtwlHeader*>(base); }
inline GtwlSlot* slot(uint8_t* base, uint32_t i) {
    return reinterpret_cast<GtwlSlot*>(base + kSlotTableOffset + size_t(i) * kSlotSize);
}
inline GtwlRingHeader* ring(uint8_t* base) { return reinterpret_cast<GtwlRingHeader*>(base + kEventRingOffset); }
inline GtwlEvent* ring_events(uint8_t* base) {
    return reinterpret_cast<GtwlEvent*>(base + kEventRingOffset + kEventRingHeaderSize);
}
inline uint8_t* buffer(uint8_t* base, uint32_t slot_index, uint32_t buffer_index) {
    return base + kPixelAreaOffset + (size_t(slot_index) * kBuffersPerSlot + buffer_index) * kPixelBufferStride;
}
inline GtwlFrameHeader* frame_header(uint8_t* base, uint32_t s, uint32_t b) {
    return reinterpret_cast<GtwlFrameHeader*>(buffer(base, s, b));
}
inline const uint8_t* frame_pixels(uint8_t* base, uint32_t s, uint32_t b) { return buffer(base, s, b) + kFrameHeaderSize; }

}  // namespace gtwl
