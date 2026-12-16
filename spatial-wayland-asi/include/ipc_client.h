// ipc_client.h — acceso desde GTA5.exe (Wine) a /dev/shm/gta_wayland_ipc.
//
// Hilos que lo usan:
//   * hilo de script  : maintain() (conecta/reconecta), lectura de metadatos, colocación,
//                       envío de eventos.
//   * hilo de render  : consumo del triple buffer (consumer_front) y latido.
//   * hilo de ventana : envío de eventos de teclado (callback de ScriptHookV).
// El mapeo se protege con un SRWLOCK: lectores compartidos, remapeo exclusivo (solo el
// hilo de script remapea, y solo si el archivo de /dev/shm fue sustituido).
#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>

#include "gta_wayland_ipc.h"

class IpcClient {
public:
    static IpcClient& instance();

    // Hilo de script, una vez por tick. Devuelve true si la región es utilizable y el
    // compositor está vivo.
    bool maintain(uint64_t now_ms);

    // Contador que cambia cada vez que se resincroniza (nueva sesión o nuevo mapeo).
    uint64_t epoch() const { return epoch_.load(std::memory_order_acquire); }
    bool compositor_alive() const { return alive_.load(std::memory_order_acquire); }

    // Acceso de lectura con bloqueo compartido (RAII).
    class Reader {
    public:
        explicit Reader(IpcClient& c) : client_(c) { AcquireSRWLockShared(&client_.lock_); }
        ~Reader() { ReleaseSRWLockShared(&client_.lock_); }
        Reader(const Reader&) = delete;
        Reader& operator=(const Reader&) = delete;
        uint8_t* base() const;

    private:
        IpcClient& client_;
    };

    bool push(uint32_t type, uint32_t slot, float x, float y, uint32_t code, int32_t value, float delta);
    void heartbeat(uint64_t tick_ms);
    void shutdown();

private:
    IpcClient() = default;
    bool open_and_map_locked();
    void unmap_locked();
    void resync_locked();
    bool file_replaced_on_disk() const;

    SRWLOCK lock_ = SRWLOCK_INIT;
    SRWLOCK push_lock_ = SRWLOCK_INIT;
    std::atomic<uint8_t*> base_{nullptr};
    std::atomic<uint64_t> epoch_{0};
    std::atomic<bool> alive_{false};

    // Solo hilo de script:
    HANDLE file_ = INVALID_HANDLE_VALUE;
    HANDLE mapping_ = nullptr;
    DWORD volume_serial_ = 0;
    DWORD file_index_high_ = 0;
    DWORD file_index_low_ = 0;
    uint64_t session_ = 0;
    uint64_t last_attempt_ms_ = 0;
    uint64_t last_heartbeat_value_ = 0;
    uint64_t last_heartbeat_change_ms_ = 0;
    bool logged_missing_ = false;
};
