// renderer.h — dibujo D3D11 desde el callback de Present de ScriptHookV (hilo de render).
#pragma once

#include <d3d11.h>
#include <dxgi.h>

#include <atomic>
#include <cstdint>

#include "gta_wayland_ipc.h"
#include "scene.h"
#include "ui.h"

class Renderer {
public:
    static Renderer& instance();

    void on_present(IDXGISwapChain* swap_chain);
    // Libera recursos GPU. Solo seguro cuando el callback ya no puede ejecutarse.
    void shutdown();
    // Número de callbacks de Present en curso (para descargar la DLL con seguridad).
    int in_flight() const { return in_present_.load(std::memory_order_acquire); }

private:
    struct GpuSlot {
        ID3D11Texture2D* texture = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        bool srgb = false;
        uint32_t generation = 0;
        bool has_frame = false;
        bool opaque = false;
    };

    Renderer() = default;
    bool ensure_device(IDXGISwapChain* swap_chain);
    bool create_pipeline();
    bool ensure_depth(uint32_t width, uint32_t height);
    void release_slot(GpuSlot& slot);
    void release_all();
    void upload_slots(uint8_t* base, bool srgb);
    void upload_slot(uint8_t* base, uint32_t index, bool srgb);
    void draw_scene(const SceneSnapshot& snap, ID3D11RenderTargetView* rtv, uint32_t width, uint32_t height);
    // Escritorio plano: fondo opaco, ventanas 2D con sombra, barra de tareas y cursor.
    // Capas 2D de la interfaz (barra de tareas, menú Inicio, avisos) del modo escritorio 3D.
    void upload_ui(bool srgb);
    void draw_ui(uint32_t width, uint32_t height);
    void draw_desktop(const SceneSnapshot& snap, ID3D11RenderTargetView* rtv, uint32_t width, uint32_t height,
                      bool srgb);

    std::atomic<int> in_present_{0};
    bool failed_ = false;
    bool logged_not_d3d11_ = false;

    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader* ps_ = nullptr;
    ID3D11PixelShader* ps_ms_ = nullptr;  // variante con profundidad MSAA de la escena
    unsigned ps_ms_samples_ = 0;
    ID3D11InputLayout* layout_ = nullptr;
    ID3D11Buffer* vertex_buffer_ = nullptr;
    ID3D11Buffer* constant_buffer_ = nullptr;
    ID3D11SamplerState* sampler_ = nullptr;
    ID3D11BlendState* blend_ = nullptr;
    ID3D11RasterizerState* raster_ = nullptr;
    ID3D11DepthStencilState* depth_on_ = nullptr;
    ID3D11DepthStencilState* depth_off_ = nullptr;
    ID3D11Texture2D* depth_texture_ = nullptr;
    ID3D11DepthStencilView* depth_view_ = nullptr;
    uint32_t depth_width_ = 0;
    uint32_t depth_height_ = 0;

    GpuSlot slots_[gtwl::kMaxSlots];
    struct UiTexture {
        ID3D11Texture2D* texture = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        int x = 0, y = 0, w = 0, h = 0;
        bool srgb = false;
        bool visible = false;
        uint64_t version = ~0ull;
    };
    UiTexture ui_[ui::kLayerCount];
    uint64_t ipc_epoch_ = 0;

    // Diagnóstico periódico (SpatialWayland.log): ayuda a depurar sin ver la pantalla.
    uint64_t frame_counter_ = 0;
    uint64_t last_stats_ms_ = 0;
    uint32_t stats_drawn_ = 0;
    uint32_t stats_skipped_ = 0;
    bool logged_msaa_ = false;
};
