#include "ipc_client.h"

#include "config.h"

using namespace gtwl;

namespace {
constexpr uint64_t kRetryIntervalMs = 2000;
constexpr uint64_t kCompositorTimeoutMs = 3000;
}  // namespace

IpcClient& IpcClient::instance() {
    static IpcClient client;
    return client;
}

uint8_t* IpcClient::Reader::base() const { return client_.base_.load(std::memory_order_acquire); }

bool IpcClient::open_and_map_locked() {
    HANDLE file = CreateFileA(GTWL_SHM_WIN_PATH, GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (!logged_missing_) {
            log_line("No se encuentra %s (error %lu). ¿Está corriendo gta-wayland-compositor?", GTWL_SHM_WIN_PATH,
                     GetLastError());
            logged_missing_ = true;
        }
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || static_cast<uint64_t>(size.QuadPart) < kTotalSize) {
        log_line("Tamaño de la región IPC inesperado (%lld bytes, se esperan %llu)", size.QuadPart,
                 static_cast<unsigned long long>(kTotalSize));
        CloseHandle(file);
        return false;
    }
    HANDLE mapping = CreateFileMappingA(file, nullptr, PAGE_READWRITE, 0, 0, nullptr);
    if (!mapping) {
        log_line("CreateFileMappingA falló (%lu)", GetLastError());
        CloseHandle(file);
        return false;
    }
    void* view = MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, kTotalSize);
    if (!view) {
        log_line("MapViewOfFile falló (%lu)", GetLastError());
        CloseHandle(mapping);
        CloseHandle(file);
        return false;
    }

    auto* base = static_cast<uint8_t*>(view);
    GtwlHeader* h = header(base);
    if (load_acquire(&h->magic) == kMagic) {
        if (h->version != kVersion || h->total_size != kTotalSize || h->slot_size != kSlotSize ||
            h->max_slots != kMaxSlots || h->pixel_buffer_stride != kPixelBufferStride ||
            h->event_ring_capacity != kEventRingCapacity) {
            log_line("Versión/layout IPC incompatible (version=%u, esperada %u). Recompila ambos lados.",
                     h->version, kVersion);
            UnmapViewOfFile(view);
            CloseHandle(mapping);
            CloseHandle(file);
            return false;
        }
    }

    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileInformationByHandle(file, &info)) {
        volume_serial_ = info.dwVolumeSerialNumber;
        file_index_high_ = info.nFileIndexHigh;
        file_index_low_ = info.nFileIndexLow;
    }

    file_ = file;
    mapping_ = mapping;
    base_.store(base, std::memory_order_release);
    logged_missing_ = false;
    log_line("Región IPC mapeada en %p (%llu bytes)", view, static_cast<unsigned long long>(kTotalSize));
    return true;
}

void IpcClient::unmap_locked() {
    uint8_t* base = base_.exchange(nullptr, std::memory_order_acq_rel);
    if (base) UnmapViewOfFile(base);
    if (mapping_) CloseHandle(mapping_);
    if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
    mapping_ = nullptr;
    file_ = INVALID_HANDLE_VALUE;
    session_ = 0;
    alive_.store(false, std::memory_order_release);
}

void IpcClient::resync_locked() {
    uint8_t* base = base_.load(std::memory_order_acquire);
    if (!base) return;
    GtwlHeader* h = header(base);
    session_ = load_acquire(&h->compositor_session);

    // Recupera la propiedad del buffer frontal si GTA murió a mitad de un intercambio:
    // {back, middle, front} debe ser una permutación de {0,1,2}.
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        GtwlSlot* s = slot(base, i);
        for (int attempt = 0; attempt < 8; ++attempt) {
            uint32_t back = load_acquire(&s->producer_back) & kTbIndexMask;
            uint32_t mid = load_acquire(&s->tb_middle) & kTbIndexMask;
            uint32_t front = load_relaxed(&s->consumer_front) & kTbIndexMask;
            if (back > 2 || mid > 2 || back == mid) {
                continue;  // el productor está a mitad de publicar: reintenta
            }
            if (front > 2 || front == back || front == mid) {
                store_release(&s->consumer_front, 3 - back - mid);
                log_line("Slot %u: consumer_front reparado (%u -> %u)", i, front, 3 - back - mid);
            }
            break;
        }
    }
    last_heartbeat_value_ = load_acquire(&h->compositor_heartbeat);
    last_heartbeat_change_ms_ = GetTickCount64();
    alive_.store(true, std::memory_order_release);
    epoch_.fetch_add(1, std::memory_order_acq_rel);
    log_line("Sesión del compositor sincronizada: %016llx (pid %u)", static_cast<unsigned long long>(session_),
             h->compositor_pid);
}

bool IpcClient::file_replaced_on_disk() const {
    HANDLE f = CreateFileA(GTWL_SHM_WIN_PATH, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;  // no existe: nada nuevo a lo que cambiar
    BY_HANDLE_FILE_INFORMATION info{};
    bool replaced = false;
    if (GetFileInformationByHandle(f, &info)) {
        replaced = info.dwVolumeSerialNumber != volume_serial_ || info.nFileIndexHigh != file_index_high_ ||
                   info.nFileIndexLow != file_index_low_;
    }
    CloseHandle(f);
    return replaced;
}

bool IpcClient::maintain(uint64_t now_ms) {
    if (!base_.load(std::memory_order_acquire)) {
        if (now_ms - last_attempt_ms_ < kRetryIntervalMs) return false;
        last_attempt_ms_ = now_ms;
        AcquireSRWLockExclusive(&lock_);
        if (open_and_map_locked() && load_acquire(&header(base_.load())->magic) == kMagic) {
            resync_locked();
        }
        ReleaseSRWLockExclusive(&lock_);
        return false;
    }

    uint8_t* base = base_.load(std::memory_order_acquire);
    GtwlHeader* h = header(base);
    const bool valid = load_acquire(&h->magic) == kMagic;

    if (valid) {
        uint64_t session = load_acquire(&h->compositor_session);
        if (session != session_) {
            AcquireSRWLockExclusive(&lock_);
            resync_locked();
            ReleaseSRWLockExclusive(&lock_);
        }
        uint64_t hb = load_acquire(&h->compositor_heartbeat);
        if (hb != last_heartbeat_value_) {
            last_heartbeat_value_ = hb;
            last_heartbeat_change_ms_ = now_ms;
            if (!alive_.exchange(true, std::memory_order_acq_rel)) {
                log_line("Compositor activo de nuevo");
            }
        }
    }

    if (now_ms - last_heartbeat_change_ms_ > kCompositorTimeoutMs) {
        if (alive_.exchange(false, std::memory_order_acq_rel)) {
            log_line("El compositor no responde (latido detenido)");
        }
        // Si /dev/shm/gta_wayland_ipc se recreó (nuevo inodo), hay que remapear.
        if (now_ms - last_attempt_ms_ >= kRetryIntervalMs) {
            last_attempt_ms_ = now_ms;
            if (file_replaced_on_disk()) {
                log_line("El archivo IPC fue reemplazado: remapeando");
                AcquireSRWLockExclusive(&lock_);
                unmap_locked();
                if (open_and_map_locked() && load_acquire(&header(base_.load())->magic) == kMagic) {
                    resync_locked();
                }
                ReleaseSRWLockExclusive(&lock_);
            }
        }
    }
    return valid && alive_.load(std::memory_order_acquire);
}

bool IpcClient::push(uint32_t type, uint32_t slot_index, float x, float y, uint32_t code, int32_t value,
                     float delta) {
    Reader reader(*this);
    uint8_t* base = reader.base();
    if (!base || load_acquire(&header(base)->magic) != kMagic) return false;

    AcquireSRWLockExclusive(&push_lock_);
    GtwlRingHeader* r = ring(base);
    const uint32_t head = load_relaxed(&r->head);
    const uint32_t tail = load_acquire(&r->tail);
    bool ok = false;
    if (head - tail < kEventRingCapacity) {
        GtwlEvent& e = ring_events(base)[head & (kEventRingCapacity - 1)];
        e.type = type;
        e.slot = slot_index;
        e.x = x;
        e.y = y;
        e.code = code;
        e.value = value;
        e.delta = delta;
        e.time_ms = static_cast<uint32_t>(GetTickCount64());
        store_release(&r->head, head + 1);
        ok = true;
    }
    ReleaseSRWLockExclusive(&push_lock_);
    return ok;
}

void IpcClient::heartbeat(uint64_t tick_ms) {
    Reader reader(*this);
    uint8_t* base = reader.base();
    if (!base) return;
    store_release(&header(base)->client_heartbeat, tick_ms);
}

void IpcClient::shutdown() {
    AcquireSRWLockExclusive(&lock_);
    unmap_locked();
    ReleaseSRWLockExclusive(&lock_);
}
