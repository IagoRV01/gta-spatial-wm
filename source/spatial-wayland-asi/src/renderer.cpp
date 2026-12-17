#include "renderer.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "config.h"
#include "ipc_client.h"
#include "rage_math.h"
#include "shaders.hlsl.inc"
#include "depth_capture.h"
#include "wallpaper.h"

using namespace DirectX;
using namespace gtwl;

namespace {

template <typename T>
void safe_release(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

struct Vertex {
    float pos[3];
    float uv[2];
};

struct alignas(16) PanelConstants {
    XMFLOAT4X4 wvp;
    float cursor[4];
    float params[4];
    float tex_size[4];
    float border[4];
    float misc[4];
    XMFLOAT4X4 world;
    float cam_fwd[4];
    float depth[4];
};
static_assert(sizeof(PanelConstants) % 16 == 0, "cbuffer debe ser múltiplo de 16 bytes");

constexpr float kNearZ = 0.05f;
constexpr float kFarZ = 10000.0f;

// ---- Guardado/restauración COMPLETA del estado del pipeline (al estilo de imgui_impl_dx11) ----
struct StateBackup {
    UINT scissor_count = 0, viewport_count = 0;
    D3D11_RECT scissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
    ID3D11RasterizerState* rs = nullptr;
    ID3D11BlendState* blend = nullptr;
    FLOAT blend_factor[4] = {};
    UINT sample_mask = 0;
    UINT stencil_ref = 0;
    ID3D11DepthStencilState* dss = nullptr;
    ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    ID3D11ShaderResourceView* ps_srv = nullptr;
    ID3D11SamplerState* ps_sampler = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11VertexShader* vs = nullptr;
    ID3D11GeometryShader* gs = nullptr;
    ID3D11HullShader* hs = nullptr;
    ID3D11DomainShader* ds = nullptr;
    UINT ps_inst_count = 256, vs_inst_count = 256, gs_inst_count = 256, hs_inst_count = 256, ds_inst_count = 256;
    ID3D11ClassInstance* ps_inst[256] = {};
    ID3D11ClassInstance* vs_inst[256] = {};
    ID3D11ClassInstance* gs_inst[256] = {};
    ID3D11ClassInstance* hs_inst[256] = {};
    ID3D11ClassInstance* ds_inst[256] = {};
    ID3D11Buffer* vs_cb = nullptr;
    ID3D11Buffer* ps_cb = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ID3D11Buffer* ib = nullptr;
    ID3D11Buffer* vb = nullptr;
    UINT ib_offset = 0, vb_stride = 0, vb_offset = 0;
    DXGI_FORMAT ib_format = DXGI_FORMAT_UNKNOWN;
    ID3D11InputLayout* layout = nullptr;

    void capture(ID3D11DeviceContext* c) {
        scissor_count = viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        c->RSGetScissorRects(&scissor_count, scissors);
        c->RSGetViewports(&viewport_count, viewports);
        c->RSGetState(&rs);
        c->OMGetBlendState(&blend, blend_factor, &sample_mask);
        c->OMGetDepthStencilState(&dss, &stencil_ref);
        c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
        c->PSGetShaderResources(0, 1, &ps_srv);
        c->PSGetSamplers(0, 1, &ps_sampler);
        c->PSGetShader(&ps, ps_inst, &ps_inst_count);
        c->VSGetShader(&vs, vs_inst, &vs_inst_count);
        c->GSGetShader(&gs, gs_inst, &gs_inst_count);
        c->HSGetShader(&hs, hs_inst, &hs_inst_count);
        c->DSGetShader(&ds, ds_inst, &ds_inst_count);
        c->VSGetConstantBuffers(0, 1, &vs_cb);
        c->PSGetConstantBuffers(0, 1, &ps_cb);
        c->IAGetPrimitiveTopology(&topology);
        c->IAGetIndexBuffer(&ib, &ib_format, &ib_offset);
        c->IAGetVertexBuffers(0, 1, &vb, &vb_stride, &vb_offset);
        c->IAGetInputLayout(&layout);
    }

    static void release_instances(ID3D11ClassInstance** inst, UINT count) {
        for (UINT i = 0; i < count; ++i) safe_release(inst[i]);
    }

    void restore(ID3D11DeviceContext* c) {
        c->RSSetScissorRects(scissor_count, scissors);
        c->RSSetViewports(viewport_count, viewports);
        c->RSSetState(rs);
        safe_release(rs);
        c->OMSetBlendState(blend, blend_factor, sample_mask);
        safe_release(blend);
        c->OMSetDepthStencilState(dss, stencil_ref);
        safe_release(dss);
        c->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
        for (auto& rtv : rtvs) safe_release(rtv);
        safe_release(dsv);
        c->PSSetShaderResources(0, 1, &ps_srv);
        safe_release(ps_srv);
        c->PSSetSamplers(0, 1, &ps_sampler);
        safe_release(ps_sampler);
        c->PSSetShader(ps, ps_inst, ps_inst_count);
        safe_release(ps);
        release_instances(ps_inst, ps_inst_count);
        c->VSSetShader(vs, vs_inst, vs_inst_count);
        safe_release(vs);
        release_instances(vs_inst, vs_inst_count);
        c->GSSetShader(gs, gs_inst, gs_inst_count);
        safe_release(gs);
        release_instances(gs_inst, gs_inst_count);
        c->HSSetShader(hs, hs_inst, hs_inst_count);
        safe_release(hs);
        release_instances(hs_inst, hs_inst_count);
        c->DSSetShader(ds, ds_inst, ds_inst_count);
        safe_release(ds);
        release_instances(ds_inst, ds_inst_count);
        c->VSSetConstantBuffers(0, 1, &vs_cb);
        safe_release(vs_cb);
        c->PSSetConstantBuffers(0, 1, &ps_cb);
        safe_release(ps_cb);
        c->IASetPrimitiveTopology(topology);
        c->IASetIndexBuffer(ib, ib_format, ib_offset);
        safe_release(ib);
        c->IASetVertexBuffers(0, 1, &vb, &vb_stride, &vb_offset);
        safe_release(vb);
        c->IASetInputLayout(layout);
        safe_release(layout);
    }
};

pD3DCompile load_d3dcompile() {
    static pD3DCompile fn = nullptr;
    static bool tried = false;
    if (tried) return fn;
    tried = true;
    const char* candidates[] = {"d3dcompiler_47.dll", "d3dcompiler_46.dll", "d3dcompiler_43.dll"};
    for (const char* name : candidates) {
        HMODULE m = LoadLibraryA(name);
        if (!m) continue;
        fn = reinterpret_cast<pD3DCompile>(reinterpret_cast<void*>(GetProcAddress(m, "D3DCompile")));
        if (fn) {
            log_line("D3DCompile obtenido de %s", name);
            return fn;
        }
    }
    log_line("No se encontró D3DCompile en ningún d3dcompiler_4x.dll");
    return nullptr;
}

bool compile(pD3DCompile fn, const char* entry, const char* target, ID3DBlob** out, unsigned depth_samples = 1) {
    ID3DBlob* errors = nullptr;
    char samples[8];
    std::snprintf(samples, sizeof(samples), "%u", depth_samples);
    const D3D_SHADER_MACRO defines[] = {{"DEPTH_MS", samples}, {nullptr, nullptr}};
    HRESULT hr = fn(kSpatialShaderSource, sizeof(kSpatialShaderSource) - 1, "SpatialWayland.hlsl", defines, nullptr,
                    entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &errors);
    if (FAILED(hr)) {
        log_line("D3DCompile %s (%s) falló 0x%08lx: %s", entry, target, static_cast<unsigned long>(hr),
                 errors ? static_cast<const char*>(errors->GetBufferPointer()) : "(sin mensaje)");
        safe_release(errors);
        return false;
    }
    safe_release(errors);
    return true;
}

DXGI_FORMAT rtv_format_for(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        default: return f;
    }
}

bool is_srgb(DXGI_FORMAT f) { return f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB; }

}  // namespace

Renderer& Renderer::instance() {
    static Renderer renderer;
    return renderer;
}

bool Renderer::ensure_device(IDXGISwapChain* swap_chain) {
    ID3D11Device* device = nullptr;
    HRESULT hr = swap_chain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device));
    if (FAILED(hr) || !device) {
        if (!logged_not_d3d11_) {
            log_line("El swapchain no pertenece a un dispositivo D3D11 (hr=0x%08lx). "
                     "¿GTA V Enhanced (DX12)? Usa GTA V Legacy con DirectX 11.",
                     static_cast<unsigned long>(hr));
            logged_not_d3d11_ = true;
        }
        return false;
    }
    if (device == device_) {
        device->Release();
        return true;
    }
    if (device_) log_line("Cambio de dispositivo D3D11: recreando recursos");
    release_all();
    device_ = device;  // conserva la referencia de GetDevice
    device_->GetImmediateContext(&context_);
    if (!create_pipeline()) {
        failed_ = true;
        release_all();
        return false;
    }
    log_line("Renderer D3D11 inicializado (feature level 0x%x)", static_cast<unsigned>(device_->GetFeatureLevel()));
    return true;
}

bool Renderer::create_pipeline() {
    pD3DCompile d3d_compile = load_d3dcompile();
    if (!d3d_compile) return false;

    ID3DBlob* vs_blob = nullptr;
    ID3DBlob* ps_blob = nullptr;
    if (!compile(d3d_compile, "VSMain", "vs_4_0", &vs_blob)) return false;
    if (!compile(d3d_compile, "PSMain", "ps_4_0", &ps_blob)) {
        safe_release(vs_blob);
        return false;
    }

    bool ok = SUCCEEDED(device_->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &vs_)) &&
              SUCCEEDED(device_->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &ps_));

    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    ok = ok && SUCCEEDED(device_->CreateInputLayout(elements, 2, vs_blob->GetBufferPointer(),
                                                    vs_blob->GetBufferSize(), &layout_));
    safe_release(vs_blob);
    safe_release(ps_blob);
    if (!ok) {
        log_line("Fallo al crear shaders/input layout");
        return false;
    }

    // Quad unidad en tira de triángulos: TL, TR, BL, BR.
    const Vertex quad[4] = {
        {{-0.5f, 0.5f, 0.0f}, {0.0f, 0.0f}},
        {{0.5f, 0.5f, 0.0f}, {1.0f, 0.0f}},
        {{-0.5f, -0.5f, 0.0f}, {0.0f, 1.0f}},
        {{0.5f, -0.5f, 0.0f}, {1.0f, 1.0f}},
    };
    D3D11_BUFFER_DESC vbd = {};
    vbd.ByteWidth = sizeof(quad);
    vbd.Usage = D3D11_USAGE_IMMUTABLE;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vdata = {};
    vdata.pSysMem = quad;
    ok = SUCCEEDED(device_->CreateBuffer(&vbd, &vdata, &vertex_buffer_));

    D3D11_BUFFER_DESC cbd = {};
    cbd.ByteWidth = sizeof(PanelConstants);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ok = ok && SUCCEEDED(device_->CreateBuffer(&cbd, nullptr, &constant_buffer_));

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    ok = ok && SUCCEEDED(device_->CreateSamplerState(&sd, &sampler_));

    // Alfa premultiplicado (formato de wl_shm ARGB8888): ONE / INV_SRC_ALPHA.
    D3D11_BLEND_DESC bd = {};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN |
                                               D3D11_COLOR_WRITE_ENABLE_BLUE;  // no tocar el alfa del juego
    ok = ok && SUCCEEDED(device_->CreateBlendState(&bd, &blend_));

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;  // visibles por ambas caras (el raycast también acepta ambas)
    rd.DepthClipEnable = TRUE;
    ok = ok && SUCCEEDED(device_->CreateRasterizerState(&rd, &raster_));

    D3D11_DEPTH_STENCIL_DESC dd = {};
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_LESS;
    ok = ok && SUCCEEDED(device_->CreateDepthStencilState(&dd, &depth_on_));
    dd.DepthEnable = FALSE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    ok = ok && SUCCEEDED(device_->CreateDepthStencilState(&dd, &depth_off_));

    if (!ok) log_line("Fallo al crear estados D3D11");
    return ok;
}

bool Renderer::ensure_depth(uint32_t width, uint32_t height) {
    if (depth_view_ && depth_width_ == width && depth_height_ == height) return true;
    safe_release(depth_view_);
    safe_release(depth_texture_);
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &depth_texture_))) return false;
    if (FAILED(device_->CreateDepthStencilView(depth_texture_, nullptr, &depth_view_))) {
        safe_release(depth_texture_);
        return false;
    }
    depth_width_ = width;
    depth_height_ = height;
    return true;
}

void Renderer::release_slot(GpuSlot& s) {
    safe_release(s.srv);
    safe_release(s.texture);
    s.width = s.height = 0;
}

void Renderer::release_all() {
    wallpaper::release_gpu();
    depth_capture::release();
    safe_release(ps_ms_);
    ps_ms_samples_ = 0;
    for (auto& u : ui_) {
        safe_release(u.srv);
        safe_release(u.texture);
        u.visible = false;
        u.version = ~0ull;
    }
    for (auto& s : slots_) {
        release_slot(s);
        s.has_frame = false;
    }
    safe_release(depth_view_);
    safe_release(depth_texture_);
    depth_width_ = depth_height_ = 0;
    safe_release(depth_on_);
    safe_release(depth_off_);
    safe_release(raster_);
    safe_release(blend_);
    safe_release(sampler_);
    safe_release(constant_buffer_);
    safe_release(vertex_buffer_);
    safe_release(layout_);
    safe_release(ps_);
    safe_release(vs_);
    safe_release(context_);
    safe_release(device_);
}

void Renderer::shutdown() { release_all(); }

void Renderer::upload_slot(uint8_t* base, uint32_t index, bool srgb) {
    GpuSlot& g = slots_[index];
    GtwlSlot* s = slot(base, index);

    const uint32_t state = load_acquire(&s->state);
    const uint32_t generation = load_acquire(&s->generation);
    if (state == kSlotFree) {
        g.has_frame = false;
        g.generation = generation;
        return;
    }
    if (generation != g.generation) {
        // Ventana nueva en este slot: no mostrar nada hasta recibir su primer frame.
        g.generation = generation;
        g.has_frame = false;
    }

    uint32_t front = load_relaxed(&s->consumer_front) & kTbIndexMask;
    bool fresh = false;
    if (load_acquire(&s->tb_middle) & kTbNewFrame) {
        const uint32_t old = exchange_acq_rel(&s->tb_middle, front);
        front = old & kTbIndexMask;
        store_release(&s->consumer_front, front);
        fresh = true;
    }
    if (front > 2) return;

    // Sin frame nuevo: solo se vuelve a subir si la textura se perdió (cambio de formato
    // o de dispositivo); el buffer frontal sigue siendo nuestro y conserva el último frame.
    if (!fresh && (!g.has_frame || g.texture)) return;

    const GtwlFrameHeader* fh = frame_header(base, index, front);
    const uint32_t w = fh->width;
    const uint32_t h = fh->height;
    const uint32_t stride = fh->stride;
    if (w == 0 || h == 0 || w > kMaxWidth || h > kMaxHeight || stride < w * 4 ||
        size_t(stride) * h > kPixelBufferStride - kFrameHeaderSize) {
        return;
    }

    if (!g.texture || g.width != w || g.height != h || g.srgb != srgb) {
        release_slot(g);
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = srgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device_->CreateTexture2D(&td, nullptr, &g.texture)) ||
            FAILED(device_->CreateShaderResourceView(g.texture, nullptr, &g.srv))) {
            log_line("No se pudo crear la textura %ux%u del slot %u", w, h, index);
            release_slot(g);
            return;
        }
        g.width = w;
        g.height = h;
        g.srgb = srgb;
    }

    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(context_->Map(g.texture, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return;
    const uint8_t* src = frame_pixels(base, index, front);
    auto* dst = static_cast<uint8_t*>(mapped.pData);
    const size_t row = size_t(w) * 4;
    if (mapped.RowPitch == row && stride == row) {
        std::memcpy(dst, src, row * h);
    } else {
        for (uint32_t y = 0; y < h; ++y) {
            std::memcpy(dst + size_t(y) * mapped.RowPitch, src + size_t(y) * stride, row);
        }
    }
    context_->Unmap(g.texture, 0);
    g.has_frame = true;
    g.opaque = (fh->flags & kFrameFlagOpaque) != 0;
}

void Renderer::upload_slots(uint8_t* base, bool srgb) {
    if (load_acquire(&header(base)->magic) != kMagic) return;
    const uint64_t epoch = IpcClient::instance().epoch();
    if (epoch != ipc_epoch_) {
        ipc_epoch_ = epoch;
        for (auto& s : slots_) {
            s.has_frame = false;
            s.generation = 0xFFFFFFFFu;
        }
    }
    for (uint32_t i = 0; i < kMaxSlots; ++i) upload_slot(base, i, srgb);
}

void Renderer::draw_scene(const SceneSnapshot& snap, ID3D11RenderTargetView* rtv, uint32_t width, uint32_t height) {
    const float aspect = float(width) / float(height);
    const XMMATRIX view = view_matrix_camera_relative(snap.camera);
    const XMMATRIX proj = projection_matrix(snap.camera.fov_y_deg, aspect, kNearZ, kFarZ);
    const XMMATRIX view_proj = XMMatrixMultiply(view, proj);
    const Config& cfg = config();

    // Orden de atrás hacia delante para que la mezcla alfa entre paneles sea correcta.
    uint32_t order[kMaxSlots];
    float dist[kMaxSlots];
    uint32_t count = 0;
    for (uint32_t i = 0; i < snap.panel_count && i < kMaxSlots; ++i) {
        const PanelView& p = snap.panels[i];
        const GpuSlot& g = slots_[p.slot];
        if (!g.has_frame || !g.srv || g.generation != p.generation) {
            ++stats_skipped_;
            continue;
        }
        order[count] = i;
        dist[i] = length(p.basis.center - snap.camera.pos);
        ++count;
    }
    // Inserción (máx. 8 elementos): de más lejano a más cercano.
    for (uint32_t a = 1; a < count; ++a) {
        const uint32_t key = order[a];
        uint32_t b = a;
        while (b > 0 && dist[order[b - 1]] < dist[key]) {
            order[b] = order[b - 1];
            --b;
        }
        order[b] = key;
    }

    D3D11_VIEWPORT vp = {};
    vp.Width = float(width);
    vp.Height = float(height);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    ID3D11DeviceContext* c = context_;
    c->ClearDepthStencilView(depth_view_, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    c->OMSetRenderTargets(1, &rtv, depth_view_);
    c->RSSetViewports(1, &vp);
    c->RSSetState(raster_);
    const float blend_factor[4] = {0, 0, 0, 0};
    c->OMSetBlendState(blend_, blend_factor, 0xFFFFFFFFu);
    c->IASetInputLayout(layout_);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    const UINT stride = sizeof(Vertex), offset = 0;
    c->IASetVertexBuffers(0, 1, &vertex_buffer_, &stride, &offset);
    c->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
    c->VSSetShader(vs_, nullptr, 0);
    c->PSSetShader(ps_, nullptr, 0);
    c->GSSetShader(nullptr, nullptr, 0);
    c->HSSetShader(nullptr, nullptr, 0);
    c->DSSetShader(nullptr, nullptr, 0);
    c->VSSetConstantBuffers(0, 1, &constant_buffer_);
    c->PSSetConstantBuffers(0, 1, &constant_buffer_);
    c->PSSetSamplers(0, 1, &sampler_);

    auto write_constants = [&](const PanelConstants& pc) {
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (SUCCEEDED(c->Map(constant_buffer_, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, &pc, sizeof(pc));
            c->Unmap(constant_buffer_, 0);
        }
    };

    // Profundidad de la escena de GTA: el mundo tapa los paneles (personaje, coches, edificios).
    ID3D11ShaderResourceView* scene_depth = depth_capture::srv();
    const unsigned samples = depth_capture::sample_count();
    if (scene_depth && samples > 1 && ps_ms_samples_ != samples) {
        safe_release(ps_ms_);
        ps_ms_samples_ = samples;
        if (pD3DCompile fn = load_d3dcompile()) {
            ID3DBlob* blob = nullptr;
            if (compile(fn, "PSMain", "ps_4_1", &blob, samples)) {
                device_->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &ps_ms_);
                log_line("Shader de oclusión MSAA x%u %s", samples, ps_ms_ ? "listo" : "falló");
            }
            safe_release(blob);
        }
    }
    const bool occlude = scene_depth && config().occlusion && (samples <= 1 || ps_ms_);
    if (occlude) {
        if (samples > 1) c->PSSetShader(ps_ms_, nullptr, 0);
        c->PSSetShaderResources(1, 1, &scene_depth);
    }
    auto set_depth = [&](PanelConstants& pc, const XMMATRIX& world) {
        XMStoreFloat4x4(&pc.world, world);
        pc.cam_fwd[0] = snap.camera.forward.x;
        pc.cam_fwd[1] = snap.camera.forward.y;
        pc.cam_fwd[2] = snap.camera.forward.z;
        pc.depth[0] = snap.near_clip;
        pc.depth[1] = snap.far_clip;
        pc.depth[2] = occlude ? 1.0f : 0.0f;
        pc.depth[3] = depth_capture::reversed() ? 1.0f : 0.0f;
    };

    c->OMSetDepthStencilState(depth_on_, 0);
    for (uint32_t k = 0; k < count; ++k) {
        const PanelView& p = snap.panels[order[k]];
        const GpuSlot& g = slots_[p.slot];
        if (cfg.bezel) {
            // Marco: una placa oscura algo mayor y un poco por detrás, como la carcasa de una
            // pantalla o de un cartel del juego.
            PanelBasis frame = p.basis;
            const float border = std::max(0.02f, p.basis.width_m * 0.012f);
            frame.width_m += border * 2.0f;
            frame.height_m += border * 2.0f;
            frame.center = frame.center - frame.normal * 0.012f;
            const XMMATRIX fw = panel_world_matrix_camera_relative(frame, snap.camera.pos);
            PanelConstants fc = {};
            XMStoreFloat4x4(&fc.wvp, XMMatrixMultiply(fw, view_proj));
            fc.params[2] = 4.0f;
            fc.tex_size[0] = frame.width_m * 100.0f;
            fc.tex_size[1] = frame.height_m * 100.0f;
            fc.border[0] = 0.06f; fc.border[1] = 0.065f; fc.border[2] = 0.075f; fc.border[3] = 1.0f;
            fc.misc[1] = border * 100.0f;
            set_depth(fc, fw);
            write_constants(fc);
            ID3D11ShaderResourceView* null_srv = nullptr;
            c->PSSetShaderResources(0, 1, &null_srv);
            c->Draw(4, 0);
        }
        PanelConstants pc = {};
        const XMMATRIX world = panel_world_matrix_camera_relative(p.basis, snap.camera.pos);
        XMStoreFloat4x4(&pc.wvp, XMMatrixMultiply(world, view_proj));
        set_depth(pc, world);
        pc.misc[3] = 1.0f;  // panel 3D: trasera opaca
        pc.cursor[0] = p.cursor_u;
        pc.cursor[1] = p.cursor_v;
        pc.cursor[2] = cfg.cursor_scale;
        pc.cursor[3] = p.cursor_visible ? 1.0f : 0.0f;
        pc.params[0] = cfg.opacity;
        pc.params[1] = float((p.targeted ? 1 : 0) | (p.focused ? 2 : 0));
        pc.params[2] = 0.0f;
        pc.params[3] = g.opaque ? 1.0f : 0.0f;
        pc.tex_size[0] = float(g.width);
        pc.tex_size[1] = float(g.height);
        pc.tex_size[2] = 1.0f / float(g.width);
        pc.tex_size[3] = 1.0f / float(g.height);
        if (p.focused) {  // naranja: recibe teclado
            pc.border[0] = 1.0f; pc.border[1] = 0.55f; pc.border[2] = 0.1f; pc.border[3] = 0.95f;
        } else {          // cian: apuntada
            pc.border[0] = 0.2f; pc.border[1] = 0.8f; pc.border[2] = 1.0f; pc.border[3] = 0.85f;
        }
        write_constants(pc);
        c->PSSetShaderResources(0, 1, &g.srv);
        c->Draw(4, 0);
        ++stats_drawn_;
    }
    if (occlude) {
        if (samples > 1) c->PSSetShader(ps_, nullptr, 0);
        ID3D11ShaderResourceView* null_srv = nullptr;
        c->PSSetShaderResources(1, 1, &null_srv);
    }

    // Diagnóstico cada ~5 s: dónde cae el centro del primer panel en clip space.
    const uint64_t now = GetTickCount64();
    if (now - last_stats_ms_ >= 5000) {
        last_stats_ms_ = now;
        char panel_info[256] = "sin paneles";
        if (snap.panel_count > 0) {
            const PanelView& p = snap.panels[0];
            const GpuSlot& g = slots_[p.slot];
            const XMMATRIX wvp = XMMatrixMultiply(panel_world_matrix_camera_relative(p.basis, snap.camera.pos), view_proj);
            const XMVECTOR clip = XMVector4Transform(XMVectorSet(0, 0, 0, 1), wvp);
            const float w = XMVectorGetW(clip);
            std::snprintf(panel_info, sizeof(panel_info),
                          "slot %u gen %u/%u tex=%ux%u has_frame=%d dist=%.2fm clip=(%.2f,%.2f,%.3f,w=%.2f) ndc=(%.2f,%.2f)",
                          p.slot, p.generation, g.generation, g.width, g.height, g.has_frame ? 1 : 0,
                          length(p.basis.center - snap.camera.pos), XMVectorGetX(clip), XMVectorGetY(clip),
                          XMVectorGetZ(clip), w, w != 0 ? XMVectorGetX(clip) / w : 0.0f,
                          w != 0 ? XMVectorGetY(clip) / w : 0.0f);
        }
        log_line("render: frames=%llu bb=%ux%u paneles=%u dibujados=%u omitidos=%u cam=(%.1f,%.1f,%.1f) fov=%.1f | %s",
                 static_cast<unsigned long long>(frame_counter_), width, height, snap.panel_count, stats_drawn_,
                 stats_skipped_, snap.camera.pos.x, snap.camera.pos.y, snap.camera.pos.z, snap.camera.fov_y_deg,
                 panel_info);
        stats_drawn_ = stats_skipped_ = 0;
    }

    draw_ui(width, height);

    if (snap.screen_cursor_visible) {
        // Quad de 24 px cuyo vértice superior izquierdo es el punto activo del cursor.
        const float size = 24.0f * cfg.cursor_scale;
        const float sx = size / float(width) * 2.0f;
        const float sy = size / float(height) * 2.0f;
        const float cx = snap.screen_cursor_x * 2.0f - 1.0f + sx * 0.5f;
        const float cy = 1.0f - snap.screen_cursor_y * 2.0f - sy * 0.5f;
        PanelConstants pc = {};
        XMStoreFloat4x4(&pc.wvp, XMMATRIX(sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, 0, 0, cx, cy, 0, 1));
        pc.params[0] = 1.0f;
        pc.params[2] = 1.0f;  // modo cursor de pantalla
        write_constants(pc);
        ID3D11ShaderResourceView* null_srv = nullptr;
        c->PSSetShaderResources(0, 1, &null_srv);
        c->OMSetDepthStencilState(depth_off_, 0);
        c->Draw(4, 0);
    }
}

void Renderer::upload_ui(bool srgb) {
    for (int id = 0; id < ui::kLayerCount; ++id) {
        UiTexture& u = ui_[id];
        ui::Layer layer;
        if (!ui::fetch_layer(id, u.version, layer)) continue;
        u.visible = layer.visible && layer.w > 0 && layer.h > 0 && layer.pixels.size() == size_t(layer.w) * layer.h;
        if (!u.visible) continue;
        if (!u.texture || u.w != layer.w || u.h != layer.h || u.srgb != srgb) {
            safe_release(u.srv);
            safe_release(u.texture);
            D3D11_TEXTURE2D_DESC td = {};
            td.Width = UINT(layer.w);
            td.Height = UINT(layer.h);
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = srgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DYNAMIC;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(device_->CreateTexture2D(&td, nullptr, &u.texture)) ||
                FAILED(device_->CreateShaderResourceView(u.texture, nullptr, &u.srv))) {
                safe_release(u.texture);
                u.visible = false;
                continue;
            }
            u.w = layer.w;
            u.h = layer.h;
            u.srgb = srgb;
        }
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (FAILED(context_->Map(u.texture, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            u.visible = false;
            continue;
        }
        const size_t row = size_t(layer.w) * 4;
        for (int y = 0; y < layer.h; ++y) {
            std::memcpy(static_cast<uint8_t*>(m.pData) + size_t(y) * m.RowPitch, layer.pixels.data() + size_t(y) * layer.w, row);
        }
        context_->Unmap(u.texture, 0);
        u.x = layer.x;
        u.y = layer.y;
    }
}

void Renderer::draw_ui(uint32_t width, uint32_t height) {
    ID3D11DeviceContext* c = context_;
    const float W = float(width), H = float(height);
    bool any = false;
    for (const auto& u : ui_) any = any || (u.visible && u.srv);
    if (!any) return;
    c->OMSetDepthStencilState(depth_off_, 0);
    for (const auto& u : ui_) {
        if (!u.visible || !u.srv) continue;
        const float sx = float(u.w) / W * 2.0f, sy = float(u.h) / H * 2.0f;
        const float cx = (float(u.x) + float(u.w) * 0.5f) / W * 2.0f - 1.0f;
        const float cy = 1.0f - (float(u.y) + float(u.h) * 0.5f) / H * 2.0f;
        PanelConstants pc = {};
        XMStoreFloat4x4(&pc.wvp, XMMATRIX(sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, 0, 0, cx, cy, 0, 1));
        pc.params[0] = 1.0f;
        pc.tex_size[0] = float(u.w);
        pc.tex_size[1] = float(u.h);
        pc.tex_size[2] = 1.0f / float(u.w);
        pc.tex_size[3] = 1.0f / float(u.h);
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (SUCCEEDED(c->Map(constant_buffer_, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, &pc, sizeof(pc));
            c->Unmap(constant_buffer_, 0);
        }
        c->PSSetShaderResources(0, 1, &u.srv);
        c->Draw(4, 0);
    }
}

void Renderer::draw_desktop(const SceneSnapshot& snap, ID3D11RenderTargetView* rtv, uint32_t width, uint32_t height,
                            bool srgb) {
    const float W = float(width), H = float(height);
    ID3D11DeviceContext* c = context_;
    D3D11_VIEWPORT vp = {};
    vp.Width = W;
    vp.Height = H;
    vp.MaxDepth = 1.0f;
    c->OMSetRenderTargets(1, &rtv, nullptr);
    c->RSSetViewports(1, &vp);
    c->RSSetState(raster_);
    const float blend_factor[4] = {0, 0, 0, 0};
    c->OMSetBlendState(blend_, blend_factor, 0xFFFFFFFFu);
    c->OMSetDepthStencilState(depth_off_, 0);
    c->IASetInputLayout(layout_);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    const UINT stride = sizeof(Vertex), offset = 0;
    c->IASetVertexBuffers(0, 1, &vertex_buffer_, &stride, &offset);
    c->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
    c->VSSetShader(vs_, nullptr, 0);
    c->PSSetShader(ps_, nullptr, 0);
    c->GSSetShader(nullptr, nullptr, 0);
    c->HSSetShader(nullptr, nullptr, 0);
    c->DSSetShader(nullptr, nullptr, 0);
    c->VSSetConstantBuffers(0, 1, &constant_buffer_);
    c->PSSetConstantBuffers(0, 1, &constant_buffer_);
    c->PSSetSamplers(0, 1, &sampler_);

    // Quad unidad -> rectángulo en píxeles (x, y = esquina superior izquierda).
    auto rect_matrix = [&](float x, float y, float w, float h) {
        const float sx = w / W * 2.0f, sy = h / H * 2.0f;
        const float cx = (x + w * 0.5f) / W * 2.0f - 1.0f;
        const float cy = 1.0f - (y + h * 0.5f) / H * 2.0f;
        return XMMATRIX(sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, 0, 0, cx, cy, 0, 1);
    };
    auto draw = [&](const PanelConstants& pc, ID3D11ShaderResourceView* srv) {
        D3D11_MAPPED_SUBRESOURCE m = {};
        if (SUCCEEDED(c->Map(constant_buffer_, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            std::memcpy(m.pData, &pc, sizeof(pc));
            c->Unmap(constant_buffer_, 0);
        }
        c->PSSetShaderResources(0, 1, &srv);
        c->Draw(4, 0);
    };
    auto solid = [&](float x, float y, float w, float h, float r, float g, float b, float a, float radius) {
        PanelConstants pc = {};
        XMStoreFloat4x4(&pc.wvp, rect_matrix(x, y, w, h));
        pc.params[2] = 4.0f;
        pc.tex_size[0] = w;
        pc.tex_size[1] = h;
        pc.border[0] = r; pc.border[1] = g; pc.border[2] = b; pc.border[3] = a;
        pc.misc[1] = radius;
        draw(pc, nullptr);
    };
    auto window_quad = [&](const GpuSlot& g, float x, float y, float w, float h, float opacity) {
        PanelConstants pc = {};
        XMStoreFloat4x4(&pc.wvp, rect_matrix(x, y, w, h));
        pc.params[0] = opacity;
        pc.params[3] = g.opaque ? 1.0f : 0.0f;
        pc.tex_size[0] = float(g.width);
        pc.tex_size[1] = float(g.height);
        pc.tex_size[2] = 1.0f / float(g.width);
        pc.tex_size[3] = 1.0f / float(g.height);
        draw(pc, g.srv);
    };
    auto usable = [&](uint32_t slot, uint32_t generation) -> const GpuSlot* {
        if (slot >= kMaxSlots) return nullptr;
        const GpuSlot& g = slots_[slot];
        return (g.has_frame && g.srv && g.generation == generation) ? &g : nullptr;
    };

    // 1. Fondo opaco: tapa el juego, su HUD y lo que dibujen otros mods.
    {
        ID3D11ShaderResourceView* wp = wallpaper::get(device_, width, height, srgb);
        PanelConstants pc = {};
        XMStoreFloat4x4(&pc.wvp, rect_matrix(0, 0, W, H));
        pc.params[2] = 2.0f;
        pc.params[3] = wp ? 1.0f : 0.0f;
        draw(pc, wp);
    }

    // 2. Ventanas, de atrás hacia delante, con sombra.
    constexpr float kShadow = 22.0f;
    for (uint32_t k = 0; k < snap.desk_count; ++k) {
        const DeskWindow& d = snap.desk[k];
        const GpuSlot* g = usable(d.slot, d.generation);
        if (!g) continue;
        PanelConstants sh = {};
        XMStoreFloat4x4(&sh.wvp, rect_matrix(d.x - kShadow, d.y - kShadow + 6.0f, d.w + 2 * kShadow, d.h + 2 * kShadow));
        sh.params[2] = 3.0f;
        sh.tex_size[0] = d.w + 2 * kShadow;
        sh.tex_size[1] = d.h + 2 * kShadow;
        sh.misc[0] = kShadow;
        sh.misc[1] = 6.0f;
        draw(sh, nullptr);
        window_quad(*g, d.x, d.y, d.w, d.h, 1.0f);
        ++stats_drawn_;
    }

    // 3. Barra de tareas: botón "+" (terminal nueva) y miniaturas de las ventanas.
    const float bar_h = snap.taskbar_height;
    if (bar_h > 0.0f) {
        solid(0, H - bar_h, W, bar_h, 0.04f, 0.05f, 0.08f, 0.86f, 0.0f);
        solid(0, H - bar_h, W, 1.0f, 1.0f, 1.0f, 1.0f, 0.08f, 0.0f);
        for (uint32_t k = 0; k < snap.task_count; ++k) {
            const TaskItem& t = snap.task[k];
            const float bg = t.focused ? 0.16f : (t.hovered ? 0.11f : 0.05f);
            solid(t.x, t.y, t.w, t.h, 1.0f, 1.0f, 1.0f, bg, 6.0f);
            if (t.slot == kNoSlot) {
                const float cx = t.x + t.w * 0.5f, cy = t.y + t.h * 0.5f;
                solid(cx - 9.0f, cy - 1.5f, 18.0f, 3.0f, 1.0f, 1.0f, 1.0f, 0.9f, 1.5f);
                solid(cx - 1.5f, cy - 9.0f, 3.0f, 18.0f, 1.0f, 1.0f, 1.0f, 0.9f, 1.5f);
                continue;
            }
            if (const GpuSlot* g = usable(t.slot, t.generation)) {
                const float pad = 5.0f;
                const float aw = t.w - 2 * pad, ah = t.h - 2 * pad - 3.0f;
                const float s = std::min(aw / float(g->width), ah / float(g->height));
                const float tw = std::round(float(g->width) * s), th = std::round(float(g->height) * s);
                window_quad(*g, std::round(t.x + (t.w - tw) * 0.5f), std::round(t.y + pad + (ah - th) * 0.5f), tw, th,
                            t.minimized ? 0.45f : 1.0f);
            }
            if (t.focused) solid(t.x + t.w * 0.3f, t.y + t.h - 3.0f, t.w * 0.4f, 3.0f, 0.24f, 0.62f, 1.0f, 1.0f, 1.5f);
            else solid(t.x + t.w * 0.44f, t.y + t.h - 3.0f, t.w * 0.12f, 3.0f, 1.0f, 1.0f, 1.0f, 0.45f, 1.5f);
        }
    }

    // 4. Cursor encima de todo.
    const Config& cfg = config();
    const float size = 24.0f * cfg.cursor_scale;
    PanelConstants cur = {};
    XMStoreFloat4x4(&cur.wvp, rect_matrix(std::round(snap.screen_cursor_x * (W - 1.0f)),
                                          std::round(snap.screen_cursor_y * (H - 1.0f)), size, size));
    cur.params[0] = 1.0f;
    cur.params[2] = 1.0f;
    draw(cur, nullptr);

    const uint64_t now = GetTickCount64();
    if (now - last_stats_ms_ >= 5000) {
        last_stats_ms_ = now;
        log_line("render escritorio: frames=%llu bb=%ux%u ventanas=%u dibujadas=%u barra=%u fondo=%s",
                 static_cast<unsigned long long>(frame_counter_), width, height, snap.desk_count, stats_drawn_,
                 snap.task_count, wallpaper::get(device_, width, height, srgb) ? "imagen" : "degradado");
        stats_drawn_ = stats_skipped_ = 0;
    }
}

void Renderer::on_present(IDXGISwapChain* swap_chain) {
    in_present_.fetch_add(1, std::memory_order_acq_rel);
    struct Leave {
        std::atomic<int>& c;
        ~Leave() { c.fetch_sub(1, std::memory_order_acq_rel); }
    } leave{in_present_};

    if (failed_ || !swap_chain) return;
    ++frame_counter_;
    if (!ensure_device(swap_chain)) return;

    ID3D11Texture2D* back_buffer = nullptr;
    if (FAILED(swap_chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back_buffer))) ||
        !back_buffer) {
        return;
    }
    D3D11_TEXTURE2D_DESC bb = {};
    back_buffer->GetDesc(&bb);
    if (bb.Width == 0 || bb.Height == 0) {
        back_buffer->Release();
        return;
    }
    depth_capture::on_present(device_, context_, bb.Width, bb.Height);
    g_screen_aspect.store(float(bb.Width) / float(bb.Height), std::memory_order_relaxed);
    g_screen_width.store(bb.Width, std::memory_order_relaxed);
    g_screen_height.store(bb.Height, std::memory_order_relaxed);
    const DXGI_FORMAT rtv_format = rtv_format_for(bb.Format);
    const bool srgb = is_srgb(rtv_format);

    // Latido + subida de frames nuevos (bloqueo compartido del mapeo IPC).
    {
        IpcClient& ipc = IpcClient::instance();
        IpcClient::Reader reader(ipc);
        if (uint8_t* base = reader.base()) {
            store_release(&header(base)->client_heartbeat, GetTickCount64());
            upload_slots(base, srgb);
        }
    }
    upload_ui(srgb);
    bool ui_visible = false;
    for (const auto& u : ui_) ui_visible = ui_visible || u.visible;

    SceneSnapshot snap;
    if (!SceneBuffer::instance().get(config().camera_latency_frames, snap) ||
        (snap.panel_count == 0 && !snap.screen_cursor_visible && !snap.flat_desktop && !ui_visible)) {
        back_buffer->Release();
        return;
    }

    D3D11_RENDER_TARGET_VIEW_DESC rtvd = {};
    rtvd.Format = rtv_format;
    rtvd.ViewDimension = bb.SampleDesc.Count > 1 ? D3D11_RTV_DIMENSION_TEXTURE2DMS : D3D11_RTV_DIMENSION_TEXTURE2D;
    ID3D11RenderTargetView* rtv = nullptr;
    // El RTV se crea y libera en cada frame: retener el back buffer rompería ResizeBuffers.
    if (FAILED(device_->CreateRenderTargetView(back_buffer, &rtvd, &rtv)) || !rtv) {
        back_buffer->Release();
        return;
    }
    back_buffer->Release();

    if (bb.SampleDesc.Count > 1 && !logged_msaa_) {
        log_line("Back buffer MSAA x%u (formato %d): no soportado, no se dibuja", bb.SampleDesc.Count,
                 static_cast<int>(bb.Format));
        logged_msaa_ = true;
    }
    if (bb.SampleDesc.Count > 1 || !ensure_depth(bb.Width, bb.Height)) {
        rtv->Release();
        return;
    }

    // Nuestras llamadas pasan por los ganchos de profundidad: que no cuenten.
    depth_capture::set_internal(true);
    StateBackup backup;
    backup.capture(context_);
    if (snap.flat_desktop) draw_desktop(snap, rtv, bb.Width, bb.Height, srgb);
    else draw_scene(snap, rtv, bb.Width, bb.Height);
    ID3D11ShaderResourceView* null_srvs[2] = {nullptr, nullptr};
    context_->PSSetShaderResources(0, 2, null_srvs);
    backup.restore(context_);
    depth_capture::set_internal(false);
    rtv->Release();
}
