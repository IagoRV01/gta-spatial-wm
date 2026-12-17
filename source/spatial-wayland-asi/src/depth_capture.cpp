#include "depth_capture.h"

#include <atomic>
#include <cstring>

#include "config.h"

namespace depth_capture {
namespace {

// Índices en la vtable de ID3D11DeviceContext (IUnknown 0-2, ID3D11DeviceChild 3-6).
constexpr int kOMSetRenderTargets = 33;
constexpr int kOMSetRenderTargetsAndUAVs = 34;
constexpr int kClearDepthStencilView = 53;

using OMSetRT = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*,
                                          ID3D11DepthStencilView*);
using OMSetRTUAV = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*,
                                             ID3D11DepthStencilView*, UINT, UINT, ID3D11UnorderedAccessView* const*,
                                             const UINT*);
using ClearDSV = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11DepthStencilView*, UINT, FLOAT, UINT8);

// Una entrada por vtable enganchada (inmediato y diferido pueden ser clases distintas).
struct HookedVtable {
    void** vtable = nullptr;
    OMSetRT om = nullptr;
    OMSetRTUAV om_uav = nullptr;
    ClearDSV clear = nullptr;
};
HookedVtable g_vt[4];
std::atomic<int> g_vt_count{0};

const HookedVtable* find_vt(void* self) {
    void** vt = *reinterpret_cast<void***>(self);
    const int n = g_vt_count.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i) {
        if (g_vt[i].vtable == vt) return &g_vt[i];
    }
    return nullptr;
}

struct Candidate {
    std::atomic<ID3D11DepthStencilView*> dsv{nullptr};
    std::atomic<uint32_t> binds{0};
    std::atomic<uint32_t> clear_bits{0};
    std::atomic<bool> cleared{false};
};
constexpr int kCandidates = 24;
Candidate g_cands[kCandidates];

std::atomic<bool> g_internal{false};
std::atomic<DWORD> g_render_thread{0};

void note(ID3D11DepthStencilView* dsv, bool clear, float value) {
    if (!dsv) return;
    if (g_internal.load(std::memory_order_relaxed) && GetCurrentThreadId() == g_render_thread.load(std::memory_order_relaxed)) {
        return;
    }
    for (Candidate& c : g_cands) {
        ID3D11DepthStencilView* cur = c.dsv.load(std::memory_order_acquire);
        if (cur == nullptr) {
            ID3D11DepthStencilView* expected = nullptr;
            if (c.dsv.compare_exchange_strong(expected, dsv, std::memory_order_acq_rel)) {
                dsv->AddRef();  // la referencia propia se suelta al cerrar el frame
                cur = dsv;
            } else {
                cur = expected;
            }
        }
        if (cur == dsv) {
            if (clear) {
                uint32_t bits;
                std::memcpy(&bits, &value, sizeof(bits));
                c.clear_bits.store(bits, std::memory_order_relaxed);
                c.cleared.store(true, std::memory_order_relaxed);
            } else {
                c.binds.fetch_add(1, std::memory_order_relaxed);
            }
            return;
        }
    }
}

void STDMETHODCALLTYPE hk_om(ID3D11DeviceContext* self, UINT n, ID3D11RenderTargetView* const* rtv,
                            ID3D11DepthStencilView* dsv) {
    note(dsv, false, 0.0f);
    if (const HookedVtable* h = find_vt(self)) h->om(self, n, rtv, dsv);
}

void STDMETHODCALLTYPE hk_om_uav(ID3D11DeviceContext* self, UINT n, ID3D11RenderTargetView* const* rtv,
                                ID3D11DepthStencilView* dsv, UINT uav_start, UINT uav_count,
                                ID3D11UnorderedAccessView* const* uavs, const UINT* counts) {
    note(dsv, false, 0.0f);
    if (const HookedVtable* h = find_vt(self)) h->om_uav(self, n, rtv, dsv, uav_start, uav_count, uavs, counts);
}

void STDMETHODCALLTYPE hk_clear(ID3D11DeviceContext* self, ID3D11DepthStencilView* dsv, UINT flags, FLOAT depth,
                               UINT8 stencil) {
    if (flags & D3D11_CLEAR_DEPTH) note(dsv, true, depth);
    if (const HookedVtable* h = find_vt(self)) h->clear(self, dsv, flags, depth, stencil);
}

bool patch(void** slot, void* hook, void** original) {
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    *original = *slot;
    *slot = hook;
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), old, &ignored);
    return true;
}

void hook_vtable(ID3D11DeviceContext* ctx, const char* what) {
    if (!ctx) return;
    void** vt = *reinterpret_cast<void***>(ctx);
    if (find_vt(ctx)) return;  // misma clase que una ya enganchada
    const int i = g_vt_count.load(std::memory_order_relaxed);
    if (i >= 4) return;
    HookedVtable& h = g_vt[i];
    h.vtable = vt;
    void* o1 = nullptr;
    void* o2 = nullptr;
    void* o3 = nullptr;
    // Los originales se guardan ANTES de publicar la entrada; los ganchos solo se activan
    // cuando el contador la incluye.
    o1 = vt[kOMSetRenderTargets];
    o2 = vt[kOMSetRenderTargetsAndUAVs];
    o3 = vt[kClearDepthStencilView];
    h.om = reinterpret_cast<OMSetRT>(o1);
    h.om_uav = reinterpret_cast<OMSetRTUAV>(o2);
    h.clear = reinterpret_cast<ClearDSV>(o3);
    g_vt_count.store(i + 1, std::memory_order_release);
    void* ignored = nullptr;
    const bool ok = patch(&vt[kOMSetRenderTargets], reinterpret_cast<void*>(&hk_om), &ignored) &&
                    patch(&vt[kOMSetRenderTargetsAndUAVs], reinterpret_cast<void*>(&hk_om_uav), &ignored) &&
                    patch(&vt[kClearDepthStencilView], reinterpret_cast<void*>(&hk_clear), &ignored);
    log_line("Profundidad: vtable del contexto %s %p %s", what, static_cast<void*>(vt), ok ? "enganchada" : "NO enganchada");
}

bool g_installed = false;
ID3D11Texture2D* g_texture = nullptr;
ID3D11ShaderResourceView* g_srv = nullptr;
ID3D11Texture2D* g_failed = nullptr;  // textura sin vista posible (no se reintenta)
uint32_t g_samples = 1;
bool g_reversed = true;
uint32_t g_frames_without = 0;
float g_current_avg = 0.0f;  // usos/frame recientes de la textura elegida (media móvil)

template <typename T>
void safe_release(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

DXGI_FORMAT srv_format(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_D16_UNORM: return DXGI_FORMAT_R16_UNORM;
        default: return DXGI_FORMAT_UNKNOWN;
    }
}

}  // namespace

void set_internal(bool internal) { g_internal.store(internal, std::memory_order_relaxed); }

ID3D11ShaderResourceView* srv() { return g_srv; }
uint32_t sample_count() { return g_samples; }
bool reversed() { return g_reversed; }

void on_present(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t width, uint32_t height) {
    g_render_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    if (!g_installed) {
        g_installed = true;
        hook_vtable(context, "inmediato");
        ID3D11DeviceContext* deferred = nullptr;
        if (SUCCEEDED(device->CreateDeferredContext(0, &deferred)) && deferred) {
            hook_vtable(deferred, "diferido");
            deferred->Release();
        }
        return;
    }

    // Cierra el frame: la profundidad del tamaño de pantalla más usada.
    ID3D11Texture2D* best = nullptr;
    D3D11_TEXTURE2D_DESC best_desc = {};
    uint32_t best_binds = 0, current_binds = 0;
    bool best_cleared = false;
    float best_clear = 0.0f;
    for (Candidate& c : g_cands) {
        ID3D11DepthStencilView* dsv = c.dsv.exchange(nullptr, std::memory_order_acq_rel);
        const uint32_t binds = c.binds.exchange(0, std::memory_order_relaxed);
        const bool cleared = c.cleared.exchange(false, std::memory_order_relaxed);
        const uint32_t bits = c.clear_bits.load(std::memory_order_relaxed);
        if (!dsv) continue;
        ID3D11Resource* res = nullptr;
        dsv->GetResource(&res);
        ID3D11Texture2D* tex = nullptr;
        if (res) {
            res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex));
            res->Release();
        }
        if (tex) {
            D3D11_TEXTURE2D_DESC d;
            tex->GetDesc(&d);
            if (d.Width == width && d.Height == height) {
                if (tex == g_texture) current_binds = binds;
                if (binds > best_binds) {
                    safe_release(best);
                    best = tex;
                    tex = nullptr;
                    best_desc = d;
                    best_binds = binds;
                    best_cleared = cleared;
                    std::memcpy(&best_clear, &bits, sizeof(best_clear));
                }
            }
            safe_release(tex);
        }
        dsv->Release();
    }
    if (!best) {
        // Pantallas de carga o menús: si deja de verse mucho tiempo, se suelta.
        if (++g_frames_without > 120 && g_texture) {
            safe_release(g_srv);
            safe_release(g_texture);
        }
        return;
    }
    g_frames_without = 0;
    g_current_avg = g_current_avg * 0.95f + float(current_binds) * 0.05f;
    // Histéresis: solo se cambia a otra textura si se usa claramente más que la actual en
    // los últimos frames (un frame suelto en que GTA no dibuja la escena no basta).
    if (best != g_texture && g_texture && float(best_binds) <= g_current_avg * 2.0f + 2.0f) {
        safe_release(best);
        return;
    }
    if (best == g_texture || best == g_failed) {
        if (best == g_texture && best_cleared) g_reversed = best_clear < 0.5f;
        safe_release(best);
        return;
    }
    safe_release(g_srv);
    safe_release(g_texture);
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = srv_format(best_desc.Format);
    const bool ms = best_desc.SampleDesc.Count > 1;
    sd.ViewDimension = ms ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    if (sd.Format == DXGI_FORMAT_UNKNOWN || !(best_desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) ||
        FAILED(device->CreateShaderResourceView(best, &sd, &g_srv))) {
        log_line("Profundidad: la de la escena (%ux%u formato %d, bind 0x%x) no se puede leer; sin oclusión", best_desc.Width,
                 best_desc.Height, int(best_desc.Format), best_desc.BindFlags);
        safe_release(g_failed);
        g_failed = best;
        return;
    }
    g_texture = best;
    g_current_avg = float(best_binds);
    g_samples = best_desc.SampleDesc.Count;
    if (best_cleared) g_reversed = best_clear < 0.5f;
    log_line("Profundidad de la escena: %ux%u formato %d MSAA x%u, %u usos/frame, %s", best_desc.Width, best_desc.Height,
             int(best_desc.Format), g_samples, best_binds, g_reversed ? "invertida" : "normal");
}

void uninstall() {
    const int n = g_vt_count.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i) {
        void** vt = g_vt[i].vtable;
        void* ignored = nullptr;
        if (vt[kOMSetRenderTargets] == reinterpret_cast<void*>(&hk_om)) patch(&vt[kOMSetRenderTargets], reinterpret_cast<void*>(g_vt[i].om), &ignored);
        if (vt[kOMSetRenderTargetsAndUAVs] == reinterpret_cast<void*>(&hk_om_uav)) patch(&vt[kOMSetRenderTargetsAndUAVs], reinterpret_cast<void*>(g_vt[i].om_uav), &ignored);
        if (vt[kClearDepthStencilView] == reinterpret_cast<void*>(&hk_clear)) patch(&vt[kClearDepthStencilView], reinterpret_cast<void*>(g_vt[i].clear), &ignored);
    }
}

void release() {
    safe_release(g_srv);
    safe_release(g_texture);
    safe_release(g_failed);
}

}  // namespace depth_capture
