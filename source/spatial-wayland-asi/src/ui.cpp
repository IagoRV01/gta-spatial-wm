#include "ui.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>

namespace ui {
namespace {

// ---------------------------------------------------------------------------------------
// Capas compartidas con el hilo de render
// ---------------------------------------------------------------------------------------

SRWLOCK g_lock = SRWLOCK_INIT;
Layer g_layers[kLayerCount];
uint64_t g_versions[kLayerCount] = {};

void publish(int id, Layer&& layer) {
    AcquireSRWLockExclusive(&g_lock);
    g_layers[id] = std::move(layer);
    ++g_versions[id];
    ReleaseSRWLockExclusive(&g_lock);
}

void set_visible(int id, bool visible) {
    AcquireSRWLockExclusive(&g_lock);
    if (g_layers[id].visible != visible) {
        g_layers[id].visible = visible;
        ++g_versions[id];
    }
    ReleaseSRWLockExclusive(&g_lock);
}

// ---------------------------------------------------------------------------------------
// Estilo
// ---------------------------------------------------------------------------------------

constexpr uint32_t kAccent = 0xFF4CA6FFu;
constexpr uint32_t kAccent2 = 0xFF2F6FE0u;
constexpr uint32_t kWhite = 0xFFFFFFFFu;
constexpr uint32_t kDim = 0xA6FFFFFFu;
constexpr uint32_t kGlass = 0xD9141822u;    // fondo de dock, reloj, tooltip
constexpr uint32_t kGlassMenu = 0xF2151924u;
constexpr uint32_t kEdge = 0x2EFFFFFFu;     // filo claro de los paneles
constexpr int kShadow = 14;                 // margen de sombra alrededor de cada panel

// Dock
constexpr int kItem = 48;
constexpr int kIconDock = 34;
constexpr int kDockPad = 8;
constexpr int kDockGap = 4;
constexpr int kDockH = kItem + kDockPad * 2;
constexpr int kDockBottom = 12;
// Reloj y avisos
constexpr int kClockW = 112;
constexpr int kClockH = 52;
constexpr int kToastW = 400;
constexpr int kToastH = 48;
// Menú Inicio
constexpr int kMenuMaxW = 700;
constexpr int kMenuMaxH = 600;
constexpr int kGridTop = 112;
constexpr int kCellH = 104;

uint32_t tile_color(const std::wstring& name) {
    static const uint32_t kPalette[] = {0xFF3D7BE0u, 0xFF2EA36Fu, 0xFFD9822Bu, 0xFFB5489Cu,
                                        0xFF8E5BD9u, 0xFFD14D4Du, 0xFF1FA2B8u, 0xFF6C8A2Eu};
    uint32_t h = 2166136261u;
    for (wchar_t c : name) h = (h ^ uint32_t(c)) * 16777619u;
    return kPalette[h % (sizeof(kPalette) / sizeof(kPalette[0]))];
}

uint32_t lighten(uint32_t argb, float k) {
    auto ch = [&](int s) {
        const float v = float((argb >> s) & 0xFF);
        return uint32_t(std::min(255.0f, v + (255.0f - v) * k)) << s;
    };
    return (argb & 0xFF000000u) | ch(16) | ch(8) | ch(0);
}

enum Font { kFontNormal, kFontSmall, kFontBold, kFontBig, kFontCount };

// ---------------------------------------------------------------------------------------
// Lienzo por software (BGRA premultiplicado)
// ---------------------------------------------------------------------------------------

class Canvas {
public:
    Canvas(int w, int h) : w_(w), h_(h), px_(size_t(w) * size_t(h), 0u) {}
    std::vector<uint32_t>& pixels() { return px_; }

    // Rectángulo con esquinas redondeadas y antialias; `bottom` permite un degradado vertical.
    void fill(float x, float y, float w, float h, uint32_t argb, float radius = 0.0f, uint32_t bottom = 0) {
        if (w <= 0.0f || h <= 0.0f) return;
        const bool grad = bottom != 0;
        const int x0 = std::max(0, int(std::floor(x))), y0 = std::max(0, int(std::floor(y)));
        const int x1 = std::min(w_, int(std::ceil(x + w))), y1 = std::min(h_, int(std::ceil(y + h)));
        const float cx = x + w * 0.5f, cy = y + h * 0.5f, hw = w * 0.5f, hh = h * 0.5f;
        radius = std::min(radius, std::min(hw, hh));
        for (int py = y0; py < y1; ++py) {
            uint32_t col = argb;
            if (grad) {
                const float t = std::clamp((py + 0.5f - y) / h, 0.0f, 1.0f);
                col = mix(argb, bottom, t);
            }
            const float a = float(col >> 24) / 255.0f;
            if (a <= 0.0f) continue;
            const float r = float((col >> 16) & 0xFF), g = float((col >> 8) & 0xFF), b = float(col & 0xFF);
            for (int px = x0; px < x1; ++px) {
                const float qx = std::fabs(px + 0.5f - cx) - hw + radius;
                const float qy = std::fabs(py + 0.5f - cy) - hh + radius;
                const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
                const float dist = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - radius;
                const float cov = std::clamp(0.5f - dist, 0.0f, 1.0f);
                if (cov > 0.0f) blend(px, py, r, g, b, a * cov);
            }
        }
    }

    // Panel de "cristal": sombra suave, filo claro de 1 px y relleno.
    void panel(float x, float y, float w, float h, float radius, uint32_t fill_color) {
        for (int i = kShadow; i > 0; i -= 2) {
            const float t = 1.0f - float(i) / float(kShadow);
            const uint32_t a = uint32_t(10.0f * t * t + 2.0f);
            fill(x - i, y - i + 4, w + 2 * i, h + 2 * i, a << 24, radius + i);
        }
        fill(x, y, w, h, kEdge, radius);
        fill(x + 1, y + 1, w - 2, h - 2, lighten(fill_color, 0.05f), radius - 1, fill_color);
    }

    // Icono kIconSize² con filtrado bilineal al tamaño pedido.
    void icon(const Icon& src, float x, float y, float size, float opacity = 1.0f, float radius = 0.0f) {
        if (src.size() != size_t(kIconSize) * kIconSize) return;
        const float half = size * 0.5f, rr = std::min(radius, half);
        const int x0 = std::max(0, int(x)), y0 = std::max(0, int(y));
        const int x1 = std::min(w_, int(std::ceil(x + size))), y1 = std::min(h_, int(std::ceil(y + size)));
        const float scale = float(kIconSize) / size;
        for (int py = y0; py < y1; ++py) {
            for (int px = x0; px < x1; ++px) {
                const float sx = (px + 0.5f - x) * scale - 0.5f, sy = (py + 0.5f - y) * scale - 0.5f;
                const int ix = int(std::floor(sx)), iy = int(std::floor(sy));
                const float fx = sx - ix, fy = sy - iy;
                float acc[4] = {0, 0, 0, 0};
                for (int k = 0; k < 4; ++k) {
                    const int tx = std::clamp(ix + (k & 1), 0, kIconSize - 1), ty = std::clamp(iy + (k >> 1), 0, kIconSize - 1);
                    const float wgt = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
                    const uint32_t v = src[size_t(ty) * kIconSize + tx];
                    acc[0] += float(v & 0xFF) * wgt;
                    acc[1] += float((v >> 8) & 0xFF) * wgt;
                    acc[2] += float((v >> 16) & 0xFF) * wgt;
                    acc[3] += float(v >> 24) * wgt;
                }
                float mask = 1.0f;
                if (rr > 0.0f) {  // recorte redondeado (p. ej. la foto del usuario en círculo)
                    const float qx = std::fabs(px + 0.5f - x - half) - half + rr;
                    const float qy = std::fabs(py + 0.5f - y - half) - half + rr;
                    const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
                    const float dist = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - rr;
                    mask = std::clamp(0.5f - dist, 0.0f, 1.0f);
                }
                const float a = acc[3] / 255.0f * opacity * mask;
                if (a <= 0.0f) continue;
                uint32_t& d = px_[size_t(py) * w_ + px];
                const float k = 1.0f - a;
                auto chan = [&](int s, float src_premul) {
                    return uint32_t(std::clamp(src_premul * opacity * mask + float((d >> s) & 0xFF) * k, 0.0f, 255.0f)) << s;
                };
                d = chan(24, acc[3]) | chan(16, acc[2]) | chan(8, acc[1]) | chan(0, acc[0]);
            }
        }
    }

    void text(int x, int y, int w, int h, const std::wstring& s, uint32_t argb, Font font, UINT format);
    static int measure(const std::wstring& s, Font font);

    // Polígono relleno (par-impar) con antialias por supermuestreo 4×4.
    void poly(const float* xy, int n, uint32_t argb) {
        if (n < 3) return;
        float minx = xy[0], maxx = xy[0], miny = xy[1], maxy = xy[1];
        for (int i = 1; i < n; ++i) {
            minx = std::min(minx, xy[2 * i]);
            maxx = std::max(maxx, xy[2 * i]);
            miny = std::min(miny, xy[2 * i + 1]);
            maxy = std::max(maxy, xy[2 * i + 1]);
        }
        const float a = float(argb >> 24) / 255.0f;
        const float r = float((argb >> 16) & 0xFF), g = float((argb >> 8) & 0xFF), b = float(argb & 0xFF);
        const int x0 = std::max(0, int(std::floor(minx))), x1 = std::min(w_, int(std::ceil(maxx)) + 1);
        const int y0 = std::max(0, int(std::floor(miny))), y1 = std::min(h_, int(std::ceil(maxy)) + 1);
        for (int py = y0; py < y1; ++py) {
            for (int px = x0; px < x1; ++px) {
                int inside = 0;
                for (int s = 0; s < 16; ++s) {
                    const float sx = px + (s % 4 + 0.5f) / 4.0f, sy = py + (s / 4 + 0.5f) / 4.0f;
                    bool in = false;
                    for (int i = 0, j = n - 1; i < n; j = i++) {
                        const float xi = xy[2 * i], yi = xy[2 * i + 1], xj = xy[2 * j], yj = xy[2 * j + 1];
                        if (((yi > sy) != (yj > sy)) && (sx < (xj - xi) * (sy - yi) / (yj - yi) + xi)) in = !in;
                    }
                    inside += in ? 1 : 0;
                }
                if (inside) blend(px, py, r, g, b, a * float(inside) / 16.0f);
            }
        }
    }
    void line(float x0, float y0, float x1, float y1, float width, uint32_t argb) {
        const float dx = x1 - x0, dy = y1 - y0, len = std::sqrt(dx * dx + dy * dy);
        if (len <= 0.0f) return;
        const float nx = -dy / len * width * 0.5f, ny = dx / len * width * 0.5f;
        const float q[8] = {x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny};
        poly(q, 4, argb);
    }
    // Arco grueso (ángulos en grados, 0 = derecha, sentido horario en pantalla).
    void arc(float cx, float cy, float radius, float width, float a0, float a1, uint32_t argb) {
        constexpr int kSeg = 14;
        float pts[(kSeg + 1) * 4];
        const float ro = radius + width * 0.5f, ri = radius - width * 0.5f;
        for (int i = 0; i <= kSeg; ++i) {
            const float t = (a0 + (a1 - a0) * float(i) / kSeg) * 3.14159265f / 180.0f;
            pts[2 * i] = cx + std::cos(t) * ro;
            pts[2 * i + 1] = cy + std::sin(t) * ro;
            pts[2 * (2 * kSeg + 1 - i)] = cx + std::cos(t) * ri;
            pts[2 * (2 * kSeg + 1 - i) + 1] = cy + std::sin(t) * ri;
        }
        poly(pts, (kSeg + 1) * 2, argb);
    }

private:
    static uint32_t mix(uint32_t a, uint32_t b, float t) {
        auto ch = [&](int s) {
            const float va = float((a >> s) & 0xFF), vb = float((b >> s) & 0xFF);
            return uint32_t(va + (vb - va) * t) << s;
        };
        return ch(24) | ch(16) | ch(8) | ch(0);
    }
    void blend(int px, int py, float r, float g, float b, float a) {
        uint32_t& d = px_[size_t(py) * size_t(w_) + size_t(px)];
        const float k = 1.0f - a;
        const uint32_t ob = uint32_t(std::lround(b * a + float(d & 0xFF) * k));
        const uint32_t og = uint32_t(std::lround(g * a + float((d >> 8) & 0xFF) * k));
        const uint32_t orr = uint32_t(std::lround(r * a + float((d >> 16) & 0xFF) * k));
        const uint32_t oa = uint32_t(std::lround(255.0f * a + float(d >> 24) * k));
        d = (std::min(oa, 255u) << 24) | (std::min(orr, 255u) << 16) | (std::min(og, 255u) << 8) | std::min(ob, 255u);
    }
    int w_, h_;
    std::vector<uint32_t> px_;
};

// ---- GDI: DC en memoria con una DIB reutilizable y las fuentes ----
struct Gdi {
    HDC dc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ old = nullptr;
    uint32_t* bits = nullptr;
    int w = 0, h = 0;
    HFONT fonts[kFontCount] = {};
    bool init = false;
};
Gdi g_gdi;

int CALLBACK font_found(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM found) {
    *reinterpret_cast<bool*>(found) = true;
    return 0;
}

void ensure_gdi(int w, int h) {
    if (!g_gdi.init) {
        g_gdi.init = true;
        g_gdi.dc = CreateCompatibleDC(nullptr);
        static const wchar_t* kFaces[] = {L"Noto Sans", L"Segoe UI", L"Cantarell", L"DejaVu Sans", L"Tahoma", L"Arial"};
        const wchar_t* face = L"Arial";
        for (const wchar_t* f : kFaces) {
            LOGFONTW lf = {};
            lf.lfCharSet = DEFAULT_CHARSET;
            wcsncpy(lf.lfFaceName, f, LF_FACESIZE - 1);
            bool found = false;
            EnumFontFamiliesExW(g_gdi.dc, &lf, font_found, reinterpret_cast<LPARAM>(&found), 0);
            if (found) {
                face = f;
                break;
            }
        }
        auto make = [&](int size, int weight) {
            return CreateFontW(-size, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
        };
        g_gdi.fonts[kFontNormal] = make(15, FW_NORMAL);
        g_gdi.fonts[kFontSmall] = make(12, FW_NORMAL);
        g_gdi.fonts[kFontBold] = make(15, FW_SEMIBOLD);
        g_gdi.fonts[kFontBig] = make(17, FW_SEMIBOLD);
    }
    if (w <= g_gdi.w && h <= g_gdi.h && g_gdi.dib) return;
    if (g_gdi.dib) {
        SelectObject(g_gdi.dc, g_gdi.old);
        DeleteObject(g_gdi.dib);
    }
    g_gdi.w = std::max(w, g_gdi.w);
    g_gdi.h = std::max(h, g_gdi.h);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = g_gdi.w;
    bi.bmiHeader.biHeight = -g_gdi.h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    g_gdi.dib = CreateDIBSection(g_gdi.dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    g_gdi.bits = static_cast<uint32_t*>(bits);
    g_gdi.old = SelectObject(g_gdi.dc, g_gdi.dib);
    SetBkMode(g_gdi.dc, TRANSPARENT);
    SetTextColor(g_gdi.dc, RGB(255, 255, 255));
}

int Canvas::measure(const std::wstring& s, Font font) {
    ensure_gdi(16, 16);
    SelectObject(g_gdi.dc, g_gdi.fonts[font]);
    SIZE sz = {};
    GetTextExtentPoint32W(g_gdi.dc, s.c_str(), int(s.size()), &sz);
    return sz.cx;
}

void Canvas::text(int x, int y, int w, int h, const std::wstring& s, uint32_t argb, Font font, UINT format) {
    if (s.empty() || w <= 0 || h <= 0) return;
    ensure_gdi(w_, h_);
    if (!g_gdi.bits) return;
    x = std::max(0, x);
    y = std::max(0, y);
    w = std::min(w, w_ - x);
    h = std::min(h, h_ - y);
    if (w <= 0 || h <= 0) return;
    for (int py = y; py < y + h; ++py) std::memset(g_gdi.bits + size_t(py) * g_gdi.w + x, 0, size_t(w) * 4);
    SelectObject(g_gdi.dc, g_gdi.fonts[font]);
    RECT rc = {x, y, x + w, y + h};
    DrawTextW(g_gdi.dc, s.c_str(), int(s.size()), &rc, format | DT_NOPREFIX | DT_SINGLELINE);
    GdiFlush();
    const float a = float(argb >> 24) / 255.0f;
    const float r = float((argb >> 16) & 0xFF), g = float((argb >> 8) & 0xFF), b = float(argb & 0xFF);
    for (int py = y; py < y + h; ++py) {
        const uint32_t* src = g_gdi.bits + size_t(py) * g_gdi.w;
        for (int px = x; px < x + w; ++px) {
            const uint32_t v = src[px];
            const uint32_t c = std::max({v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF});
            if (c) blend(px, py, r, g, b, a * float(c) / 255.0f);
        }
    }
}

// Icono o, si no hay, una baldosa redondeada con la inicial.
void app_icon(Canvas& c, const Icon* icon, const std::wstring& name, float x, float y, float size, float opacity = 1.0f,
              const wchar_t* forced = nullptr) {
    if (icon && !icon->empty()) {
        c.icon(*icon, x, y, size, opacity);
        return;
    }
    const uint32_t base = tile_color(name);
    const uint32_t a = uint32_t(255.0f * opacity) << 24;
    c.fill(x + 2, y + 2, size - 4, size - 4, (lighten(base, 0.18f) & 0xFFFFFFu) | a, size * 0.24f, (base & 0xFFFFFFu) | a);
    std::wstring letter = forced ? forced : (name.empty() ? L"?" : std::wstring(1, wchar_t(std::towupper(name[0]))));
    c.text(int(x), int(y), int(size), int(size), letter, kWhite, size >= 40 ? kFontBig : kFontBold, DT_CENTER | DT_VCENTER);
}

// Logotipo de Inicio: cuatro cuadrados con degradado.
void start_logo(Canvas& c, float cx, float cy, float size) {
    const float s = size * 0.46f, gap = size * 0.08f;
    for (int i = 0; i < 4; ++i) {
        const float x = cx - s - gap * 0.5f + (i % 2) * (s + gap);
        const float y = cy - s - gap * 0.5f + (i / 2) * (s + gap);
        c.fill(x, y, s, s, kAccent, 2.5f, kAccent2);
    }
}

std::wstring lower(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& ch : out) ch = wchar_t(std::towlower(ch));
    return out;
}

void hash_bytes(uint64_t& h, const void* data, size_t n) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
}
template <typename T>
void hash_val(uint64_t& h, const T& v) {
    hash_bytes(h, &v, sizeof(v));
}

Layer make_layer(int x, int y, int w, int h, Canvas& c) {
    Layer l;
    l.x = x;
    l.y = y;
    l.w = w;
    l.h = h;
    l.pixels = std::move(c.pixels());
    l.visible = true;
    return l;
}

}  // namespace

std::wstring widen(const char* utf8) {
    if (!utf8 || !*utf8) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w.data(), n);
    w.resize(size_t(n - 1));
    return w;
}

bool fetch_layer(int id, uint64_t& version, Layer& out) {
    AcquireSRWLockShared(&g_lock);
    const bool changed = g_versions[id] != version;
    if (changed) {
        out = g_layers[id];
        version = g_versions[id];
    }
    ReleaseSRWLockShared(&g_lock);
    return changed;
}

bool layer_visible(int id) {
    AcquireSRWLockShared(&g_lock);
    const bool v = g_layers[id].visible;
    ReleaseSRWLockShared(&g_lock);
    return v;
}

// ---------------------------------------------------------------------------------------
// Barra de tareas
// ---------------------------------------------------------------------------------------

const Icon* Taskbar::icon_of(int app) const {
    if (!icons || app < 0 || size_t(app) >= icons->size()) return nullptr;
    const Icon& ic = (*icons)[size_t(app)];
    return ic.empty() ? nullptr : &ic;
}

int Taskbar::visible_rows() const {
    if (plasma) return std::max(1, list_.h / 40);
    return std::max(1, (menu_.h - kGridTop - 12) / kCellH);
}

void Taskbar::toast(const char* utf8, uint64_t now_ms) {
    toast_text_ = widen(utf8);
    toast_until_ = now_ms + 5000;
}

void Taskbar::filter() {
    const size_t count = apps ? apps->size() : 0;
    if (query != last_query_ || count != last_app_count_ || apps_generation != last_generation_ ||
        section != last_section_ || plasma != last_plasma_) {
        if (query != last_query_ || section != last_section_) {
            scroll = 0;
            selected = 0;
        }
        last_query_ = query;
        last_app_count_ = count;
        last_generation_ = apps_generation;
        last_section_ = section;
        last_plasma_ = plasma;
        filtered_.clear();
        const std::wstring q = lower(query);
        if (plasma && q.empty() && section == 0) {
            // Favoritos = las apps ancladas en el panel del usuario.
            if (panel) {
                for (int a : panel->pinned) {
                    if (a >= 0 && size_t(a) < count) filtered_.push_back(a);
                }
            }
        } else {
            if (q.empty() || lower(L"Terminal").find(q) != std::wstring::npos) filtered_.push_back(-1);
            for (size_t i = 0; i < count; ++i) {
                if (q.empty() || lower((*apps)[i]).find(q) != std::wstring::npos) filtered_.push_back(int(i));
            }
        }
    }
    const int n = int(filtered_.size());
    const int cols = columns();
    selected = std::clamp(selected, 0, std::max(0, n - 1));
    const int rows = visible_rows();
    const int total_rows = (n + cols - 1) / cols;
    const int sel_row = selected / cols;
    if (sel_row < scroll) scroll = sel_row;
    if (sel_row >= scroll + rows) scroll = sel_row - rows + 1;
    scroll = std::clamp(scroll, 0, std::max(0, total_rows - rows));
}

void Taskbar::layout() {
    const int n = int(windows.size());
    const int sep = n > 0 ? 17 : 0;
    const int w = kDockPad * 2 + kItem * (1 + n) + kDockGap * n + sep;
    dock_ = {(screen_w - w) / 2, screen_h - kDockBottom - kDockH, w, kDockH};
    start_ = {dock_.x + kDockPad, dock_.y + kDockPad, kItem, kItem};
    items_.clear();
    int x = start_.x + kItem + sep + kDockGap;
    for (int i = 0; i < n; ++i) {
        items_.push_back({x, dock_.y + kDockPad, kItem, kItem});
        x += kItem + kDockGap;
    }
    clock_ = {screen_w - kClockW - 16, dock_.y + (kDockH - kClockH) / 2, kClockW, kClockH};
    const int mw = std::min(kMenuMaxW, screen_w - 40);
    const int max_h = std::min(kMenuMaxH, dock_.y - 30);
    const int fit_rows = std::max(1, (max_h - kGridTop - 12) / kCellH);
    const int mh = kGridTop + fit_rows * kCellH + 12;
    menu_ = {(screen_w - mw) / 2, dock_.y - 14 - mh, mw, mh};
    grid_ = {menu_.x + 24, menu_.y + kGridTop, mw - 48, visible_rows() * kCellH};
}

Hit Taskbar::hit(int mx, int my) const {
    Hit h;
    if (!shown) return h;
    if (plasma) return hit_plasma(mx, my);
    if (menu_open && menu_.contains(mx, my)) {
        h.kind = HitKind::Menu;
        if (grid_.contains(mx, my)) {
            const int cw = grid_.w / kCols;
            const int col = std::min(kCols - 1, (mx - grid_.x) / cw);
            const int idx = ((my - grid_.y) / kCellH + scroll) * kCols + col;
            if (idx >= 0 && idx < int(filtered_.size())) {
                h.kind = HitKind::MenuItem;
                h.index = idx;
            }
        }
        return h;
    }
    if (start_.contains(mx, my)) {
        h.kind = HitKind::Start;
        return h;
    }
    for (size_t i = 0; i < items_.size() && i < windows.size(); ++i) {
        if (items_[i].contains(mx, my)) {
            h.kind = HitKind::Window;
            h.index = int(windows[i].slot);
            return h;
        }
    }
    if (dock_.contains(mx, my) || clock_.contains(mx, my)) h.kind = HitKind::Taskbar;
    return h;
}

uint64_t Taskbar::state_hash() const {
    uint64_t h = 1469598103934665603ull;
    hash_val(h, shown);
    hash_val(h, menu_open);
    hash_val(h, screen_w);
    hash_val(h, screen_h);
    hash_val(h, scroll);
    hash_val(h, selected);
    hash_val(h, hover.kind);
    hash_val(h, hover.index);
    hash_val(h, clock_minute_);
    hash_val(h, toast_shown_);
    hash_val(h, apps_generation);
    hash_val(h, plasma);
    hash_val(h, play_mode);
    hash_val(h, notifications);
    for (wchar_t ch : desktop_key) hash_val(h, ch);
    if (tray) {
        hash_val(h, tray->volume);
        hash_val(h, tray->muted);
        hash_val(h, tray->net);
        hash_val(h, tray->wifi_signal);
        hash_val(h, tray->bt_present);
        hash_val(h, tray->bt_on);
        hash_bytes(h, tray->layout.data(), tray->layout.size() * sizeof(wchar_t));
        hash_bytes(h, tray->net_name.data(), tray->net_name.size() * sizeof(wchar_t));
    }
    hash_val(h, section);
    hash_val(h, panel ? panel->pinned.size() : size_t(0));
    hash_val(h, panel ? panel->valid : false);
    hash_val(h, icons ? icons->size() : size_t(0));
    hash_bytes(h, query.data(), query.size() * sizeof(wchar_t));
    hash_bytes(h, toast_text_.data(), toast_text_.size() * sizeof(wchar_t));
    for (const TaskWindow& w : windows) {
        hash_val(h, w.slot);
        hash_val(h, w.app);
        hash_val(h, w.focused);
        hash_val(h, w.minimized);
        hash_bytes(h, w.title.data(), w.title.size() * sizeof(wchar_t));
    }
    return h;
}

void Taskbar::update() {
    if (!shown) {
        if (published_) {
            for (int i = 0; i < kLayerCount; ++i) set_visible(i, false);
            published_ = false;
        }
        return;
    }
    if (plasma) {
        build_tasks();
        layout_plasma();
    }
    filter();
    if (!plasma) layout();
    SYSTEMTIME t;
    GetLocalTime(&t);
    clock_minute_ = t.wHour * 60 + t.wMinute;
    toast_shown_ = !toast_text_.empty() && GetTickCount64() < toast_until_;
    uint64_t h = state_hash();
    for (const PanelTask& tk : tasks_) {
        hash_val(h, tk.app);
        hash_val(h, tk.active);
        hash_val(h, tk.all_minimized);
        hash_val(h, tk.slots.size());
    }
    if (published_ && h == last_hash_) return;
    last_hash_ = h;
    published_ = true;
    if (plasma) {
        draw_plasma_panel();
        set_visible(kLayerClock, false);
        if (menu_open) draw_kickoff();
        else set_visible(kLayerMenu, false);
        if (toast_shown_) draw_toast();
        else set_visible(kLayerToast, false);
        if (!menu_open && (hover.kind == HitKind::Task || hover.kind == HitKind::Pager || hover.kind == HitKind::ShowDesktop ||
                           hover.kind == HitKind::Tray || hover.kind == HitKind::Play)) {
            draw_plasma_tooltip();
        } else {
            set_visible(kLayerTooltip, false);
        }
        return;
    }
    draw_dock();
    draw_clock();
    if (menu_open) draw_menu();
    else set_visible(kLayerMenu, false);
    if (toast_shown_) draw_toast();
    else set_visible(kLayerToast, false);
    if (hover.kind == HitKind::Window && !menu_open) draw_tooltip();
    else set_visible(kLayerTooltip, false);
}

void Taskbar::draw_dock() {
    const int ox = dock_.x - kShadow, oy = dock_.y - kShadow;
    Canvas c(dock_.w + kShadow * 2, dock_.h + kShadow * 2);
    c.panel(kShadow, kShadow, float(dock_.w), float(dock_.h), 18.0f, kGlass);
    auto local = [&](const Rect& r) { return Rect{r.x - ox, r.y - oy, r.w, r.h}; };

    const Rect s = local(start_);
    if (menu_open) c.fill(float(s.x), float(s.y), float(s.w), float(s.h), 0x33FFFFFFu, 12.0f);
    else if (hover.kind == HitKind::Start) c.fill(float(s.x), float(s.y), float(s.w), float(s.h), 0x1FFFFFFFu, 12.0f);
    start_logo(c, s.x + s.w * 0.5f, s.y + s.h * 0.5f, 26.0f);

    if (!windows.empty()) {
        c.fill(float(s.x + kItem + 8), float(s.y + 12), 1.0f, float(kItem - 24), 0x33FFFFFFu);
    }
    for (size_t i = 0; i < windows.size() && i < items_.size(); ++i) {
        const TaskWindow& w = windows[i];
        const Rect b = local(items_[i]);
        const bool hov = hover.kind == HitKind::Window && hover.index == int(w.slot);
        if (w.focused) c.fill(float(b.x), float(b.y), float(b.w), float(b.h), 0x2BFFFFFFu, 12.0f);
        else if (hov) c.fill(float(b.x), float(b.y), float(b.w), float(b.h), 0x1AFFFFFFu, 12.0f);
        const float io = (kItem - kIconDock) * 0.5f;
        app_icon(c, icon_of(w.app), w.title, b.x + io, b.y + io - 2.0f, float(kIconDock), w.minimized ? 0.45f : 1.0f);
        const float iw = w.focused ? 16.0f : 6.0f;
        const uint32_t ic = w.focused ? kAccent : (w.minimized ? 0x59FFFFFFu : 0xA6FFFFFFu);
        c.fill(b.x + (b.w - iw) * 0.5f, float(b.y + b.h - 5), iw, 3.0f, ic, 1.5f);
    }
    Layer l = make_layer(ox, oy, dock_.w + kShadow * 2, dock_.h + kShadow * 2, c);
    publish(kLayerDock, std::move(l));
}

void Taskbar::draw_clock() {
    const int ox = clock_.x - kShadow, oy = clock_.y - kShadow;
    Canvas c(clock_.w + kShadow * 2, clock_.h + kShadow * 2);
    c.panel(kShadow, kShadow, float(clock_.w), float(clock_.h), 14.0f, kGlass);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t hhmm[16], date[32];
    swprintf(hhmm, 16, L"%02u:%02u", t.wHour, t.wMinute);
    static const wchar_t* kDays[] = {L"dom", L"lun", L"mar", L"mié", L"jue", L"vie", L"sáb"};
    swprintf(date, 32, L"%ls %u/%u", kDays[t.wDayOfWeek % 7], t.wDay, t.wMonth);
    c.text(kShadow, kShadow + 6, clock_.w, 22, hhmm, kWhite, kFontBig, DT_CENTER | DT_VCENTER);
    c.text(kShadow, kShadow + 28, clock_.w, 18, date, kDim, kFontSmall, DT_CENTER | DT_VCENTER);
    Layer l = make_layer(ox, oy, clock_.w + kShadow * 2, clock_.h + kShadow * 2, c);
    publish(kLayerClock, std::move(l));
}

void Taskbar::draw_tooltip() {
    const TaskWindow* w = nullptr;
    size_t idx = 0;
    for (size_t i = 0; i < windows.size(); ++i) {
        if (int(windows[i].slot) == hover.index) {
            w = &windows[i];
            idx = i;
        }
    }
    if (!w || idx >= items_.size()) {
        set_visible(kLayerTooltip, false);
        return;
    }
    const std::wstring title = w->title.empty() ? L"(sin título)" : w->title;
    const int tw = std::min(420, Canvas::measure(title, kFontNormal) + 28);
    const int th = 32;
    const Rect& item = items_[idx];
    int x = item.x + item.w / 2 - tw / 2;
    x = std::clamp(x, 8, screen_w - tw - 8);
    const int y = dock_.y - 10 - th;
    Canvas c(tw + kShadow * 2, th + kShadow * 2);
    c.panel(kShadow, kShadow, float(tw), float(th), 10.0f, kGlassMenu);
    c.text(kShadow + 14, kShadow, tw - 28, th, title, kWhite, kFontNormal, DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS);
    Layer l = make_layer(x - kShadow, y - kShadow, tw + kShadow * 2, th + kShadow * 2, c);
    publish(kLayerTooltip, std::move(l));
}

void Taskbar::draw_menu() {
    const int ox = menu_.x - kShadow, oy = menu_.y - kShadow;
    Canvas c(menu_.w + kShadow * 2, menu_.h + kShadow * 2);
    const int mx = kShadow, my = kShadow;
    c.panel(float(mx), float(my), float(menu_.w), float(menu_.h), 18.0f, kGlassMenu);

    // Buscador
    const int sx = mx + 24, sy = my + 22, sw = menu_.w - 48, sh = 44;
    c.fill(float(sx), float(sy), float(sw), float(sh), 0x40FFFFFFu, 22.0f);
    c.fill(float(sx + 1), float(sy + 1), float(sw - 2), float(sh - 2), 0xFF1E2330u, 21.0f);
    // Lupa
    c.fill(float(sx + 18), float(sy + 13), 14.0f, 14.0f, 0xCCFFFFFFu, 7.0f);
    c.fill(float(sx + 20), float(sy + 15), 10.0f, 10.0f, 0xFF1E2330u, 5.0f);
    c.fill(float(sx + 29), float(sy + 26), 7.0f, 2.5f, 0xCCFFFFFFu, 1.2f);
    if (query.empty()) {
        c.text(sx + 46, sy, sw - 60, sh, L"Busca aplicaciones", 0x80FFFFFFu, kFontNormal, DT_VCENTER | DT_LEFT);
    } else {
        c.text(sx + 46, sy, sw - 60, sh, query + L"|", kWhite, kFontNormal, DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    }
    wchar_t label[64];
    if (query.empty()) swprintf(label, 64, L"Todas las aplicaciones");
    else swprintf(label, 64, L"Resultados (%d)", int(filtered_.size()));
    c.text(mx + 28, my + 76, menu_.w - 56, 26, label, kWhite, kFontBold, DT_VCENTER | DT_LEFT);

    const int rows = visible_rows();
    const int cw = grid_.w / kCols;
    const int gx = grid_.x - ox, gy = grid_.y - oy;
    for (int r = 0; r < rows; ++r) {
        for (int col = 0; col < kCols; ++col) {
            const int idx = (scroll + r) * kCols + col;
            if (idx >= int(filtered_.size())) break;
            const int app = filtered_[idx];
            const std::wstring name = app < 0 ? std::wstring(L"Terminal") : (*apps)[size_t(app)];
            const int x = gx + col * cw, y = gy + r * kCellH;
            const bool hov = hover.kind == HitKind::MenuItem && hover.index == idx;
            const bool sel = idx == selected && !query.empty();
            if (hov || sel) c.fill(float(x + 3), float(y + 2), float(cw - 6), float(kCellH - 6), hov ? 0x1FFFFFFFu : 0x264CA6FFu, 12.0f);
            app_icon(c, app < 0 ? nullptr : icon_of(app), name, x + (cw - 48) * 0.5f, float(y + 12), 48.0f, 1.0f,
                     app < 0 ? L">_" : nullptr);
            c.text(x + 4, y + 66, cw - 8, 24, name, 0xE6FFFFFFu, kFontSmall, DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS);
        }
    }
    if (filtered_.empty()) {
        c.text(gx, gy + 30, grid_.w, 30, L"Sin resultados", kDim, kFontNormal, DT_VCENTER | DT_CENTER);
    }
    const int total_rows = (int(filtered_.size()) + kCols - 1) / kCols;
    if (total_rows > rows) {
        const float track = float(rows * kCellH);
        const float th = std::max(28.0f, track * rows / total_rows);
        const float ty = gy + (track - th) * scroll / float(std::max(1, total_rows - rows));
        c.fill(float(mx + menu_.w - 12), ty, 4.0f, th, 0x59FFFFFFu, 2.0f);
    }
    Layer l = make_layer(ox, oy, menu_.w + kShadow * 2, menu_.h + kShadow * 2, c);
    publish(kLayerMenu, std::move(l));
}

void Taskbar::draw_toast() {
    const int x = screen_w - kToastW - 16, y = clock_.y - 14 - kToastH;
    Canvas c(kToastW + kShadow * 2, kToastH + kShadow * 2);
    c.panel(kShadow, kShadow, kToastW, kToastH, 14.0f, kGlassMenu);
    c.fill(kShadow + 14.0f, kShadow + 14.0f, 4.0f, kToastH - 28.0f, kAccent, 2.0f);
    c.text(kShadow + 28, kShadow, kToastW - 40, kToastH, toast_text_, kWhite, kFontNormal, DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    Layer l = make_layer(x - kShadow, y - kShadow, kToastW + kShadow * 2, kToastH + kShadow * 2, c);
    publish(kLayerToast, std::move(l));
}


// ---------------------------------------------------------------------------------------
// Bandeja del sistema y botón Jugar (iconos monocromos dibujados, como los de Plasma)
// ---------------------------------------------------------------------------------------

namespace {
constexpr uint32_t kTrayFg = 0xF2FFFFFFu;
constexpr uint32_t kTrayOff = 0x80FFFFFFu;

void icon_speaker(Canvas& c, float cx, float cy, int volume, bool muted) {
    const float body[] = {cx - 8, cy - 3, cx - 4, cy - 3, cx + 1, cy - 8, cx + 1, cy + 8, cx - 4, cy + 3, cx - 8, cy + 3};
    c.poly(body, 6, kTrayFg);
    if (muted || volume == 0) {
        c.line(cx + 4, cy - 4, cx + 10, cy + 4, 1.8f, kTrayFg);
        c.line(cx + 10, cy - 4, cx + 4, cy + 4, 1.8f, kTrayFg);
        return;
    }
    c.arc(cx + 1, cy, 4.5f, 1.7f, -55, 55, kTrayFg);
    c.arc(cx + 1, cy, 8.0f, 1.7f, -55, 55, volume > 33 ? kTrayFg : kTrayOff);
    c.arc(cx + 1, cy, 11.5f, 1.7f, -55, 55, volume > 66 ? kTrayFg : kTrayOff);
}

void icon_network(Canvas& c, float cx, float cy, int net, int signal) {
    if (net == 2) {  // Wi-Fi: abanico de arcos
        const int bars = signal > 75 ? 3 : (signal > 45 ? 2 : (signal > 15 ? 1 : 0));
        for (int i = 0; i < 3; ++i) {
            c.arc(cx, cy + 6, 4.0f + i * 4.0f, 1.8f, -135, -45, i < bars ? kTrayFg : kTrayOff);
        }
        c.fill(cx - 1.5f, cy + 4.5f, 3.0f, 3.0f, kTrayFg, 1.5f);
        return;
    }
    // Cable o sin conexión: pantalla con pie
    const uint32_t col = net == 1 ? kTrayFg : kTrayOff;
    c.fill(cx - 8, cy - 7, 16, 1.8f, col);
    c.fill(cx - 8, cy + 3.2f, 16, 1.8f, col);
    c.fill(cx - 8, cy - 7, 1.8f, 12, col);
    c.fill(cx + 6.2f, cy - 7, 1.8f, 12, col);
    c.fill(cx - 1, cy + 5, 2, 3, col);
    c.fill(cx - 4, cy + 7.5f, 8, 1.6f, col);
    if (net == 0) {
        c.line(cx - 4, cy - 4, cx + 4, cy + 2, 1.6f, kTrayFg);
        c.line(cx + 4, cy - 4, cx - 4, cy + 2, 1.6f, kTrayFg);
    }
}

void icon_bluetooth(Canvas& c, float cx, float cy, bool on) {
    const uint32_t col = on ? kTrayFg : kTrayOff;
    const float w = 1.7f;
    c.line(cx, cy - 8, cx, cy + 8, w, col);
    c.line(cx, cy - 8, cx + 5, cy - 4, w, col);
    c.line(cx + 5, cy - 4, cx - 5, cy + 4, w, col);
    c.line(cx, cy + 8, cx + 5, cy + 4, w, col);
    c.line(cx + 5, cy + 4, cx - 5, cy - 4, w, col);
}

void icon_bell(Canvas& c, float cx, float cy) {
    const float bell[] = {cx - 6, cy + 4, cx - 5, cy - 2, cx - 3, cy - 6, cx, cy - 7, cx + 3, cy - 6,
                          cx + 5, cy - 2, cx + 6, cy + 4, cx + 7.5f, cy + 5.5f, cx - 7.5f, cy + 5.5f};
    c.poly(bell, 9, kTrayFg);
    c.fill(cx - 2, cy + 6.5f, 4, 3, kTrayFg, 1.5f);
    c.fill(cx - 1, cy - 9, 2, 2.5f, kTrayFg, 1.0f);
}

void icon_gamepad(Canvas& c, float cx, float cy, bool active) {
    const uint32_t col = active ? 0xFF0C8EFFu : kTrayFg;
    c.fill(cx - 12, cy - 6, 24, 12, col, 6.0f);
    c.fill(cx - 12, cy - 2, 7, 10, col, 3.5f);
    c.fill(cx + 5, cy - 2, 7, 10, col, 3.5f);
    const uint32_t hole = 0xFF202022u;
    c.fill(cx - 8.5f, cy - 1.0f, 6, 2, hole);   // cruceta
    c.fill(cx - 6.5f, cy - 3.0f, 2, 6, hole);
    c.fill(cx + 3.0f, cy - 3.0f, 2.6f, 2.6f, hole, 1.3f);
    c.fill(cx + 6.0f, cy - 0.5f, 2.6f, 2.6f, hole, 1.3f);
}
}  // namespace

// ---------------------------------------------------------------------------------------
// Estilo Plasma: copia del panel de KDE del usuario (escritorio GTA)
// ---------------------------------------------------------------------------------------

namespace {
constexpr uint32_t kPlasmaAccent = 0xFF0C8EFFu;  // DecorationFocus del esquema del usuario
constexpr uint32_t kPlasmaPanel = 0xE6202022u;
constexpr uint32_t kPlasmaMenu = 0xF5242426u;
constexpr int kPanelMargin = 8;   // panel flotante
constexpr int kPanelH = 50;       // grosor del panel del usuario
constexpr int kRow = 40;
}  // namespace

std::wstring Taskbar::clock_text(bool date) const {
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t buf[96];
    if (!date) {
        const bool h24 = !panel || panel->clock24;
        if (h24) swprintf(buf, 96, L"%02u:%02u", t.wHour, t.wMinute);
        else swprintf(buf, 96, L"%u:%02u %ls", (t.wHour + 11) % 12 + 1, t.wMinute, t.wHour < 12 ? L"a. m." : L"p. m.");
        return buf;
    }
    static const wchar_t* kDays[] = {L"domingo", L"lunes", L"martes", L"miércoles", L"jueves", L"viernes", L"sábado"};
    static const wchar_t* kMonths[] = {L"enero", L"febrero", L"marzo", L"abril", L"mayo", L"junio", L"julio",
                                       L"agosto", L"septiembre", L"octubre", L"noviembre", L"diciembre"};
    if (!panel || panel->longdate) {
        swprintf(buf, 96, L"%ls, %u de %ls de %u", kDays[t.wDayOfWeek % 7], t.wDay, kMonths[(t.wMonth + 11) % 12], t.wYear);
    } else {
        swprintf(buf, 96, L"%02u/%02u/%04u", t.wDay, t.wMonth, t.wYear);
    }
    return buf;
}

void Taskbar::build_tasks() {
    tasks_.clear();
    std::vector<bool> used(windows.size(), false);
    auto add_windows = [&](PanelTask& t) {
        for (size_t i = 0; i < windows.size(); ++i) {
            if (!used[i] && windows[i].app == t.app && t.app >= 0) {
                used[i] = true;
                t.slots.push_back(windows[i].slot);
                if (t.title.empty()) t.title = windows[i].title;
            }
        }
    };
    if (panel) {
        for (int a : panel->pinned) {
            PanelTask t;
            t.app = a;
            t.pinned = true;
            add_windows(t);
            if (apps && a >= 0 && size_t(a) < apps->size() && t.slots.empty()) t.title = (*apps)[size_t(a)];
            tasks_.push_back(std::move(t));
        }
    }
    // Ancla para volver al escritorio normal de KDE.
    PanelTask sw;
    sw.is_switch = true;
    sw.pinned = true;
    sw.title = L"Escritorio normal";
    tasks_.push_back(sw);
    // Ventanas de apps no ancladas (agrupadas por app; sin app conocida, una por ventana).
    for (size_t i = 0; i < windows.size(); ++i) {
        if (used[i]) continue;
        PanelTask t;
        t.app = windows[i].app;
        t.title = windows[i].title;
        if (t.app >= 0) add_windows(t);
        else {
            used[i] = true;
            t.slots.push_back(windows[i].slot);
        }
        tasks_.push_back(std::move(t));
    }
    for (PanelTask& t : tasks_) {
        bool any_visible = false;
        for (uint32_t s : t.slots) {
            for (const TaskWindow& w : windows) {
                if (w.slot != s) continue;
                t.active = t.active || w.focused;
                any_visible = any_visible || !w.minimized;
            }
        }
        t.all_minimized = !t.slots.empty() && !any_visible;
    }
}

void Taskbar::layout_plasma() {
    panel_ = {kPanelMargin, screen_h - kPanelMargin - kPanelH, screen_w - 2 * kPanelMargin, kPanelH};
    int x = panel_.x + 4;
    kickoff_ = {x, panel_.y + 4, 42, 42};
    x += 46;
    const bool pager = !panel || panel->pager;
    if (pager) {
        pager_[0] = {x, panel_.y + 11, 38, 28};
        pager_[1] = {x + 40, panel_.y + 11, 38, 28};
        x += 86;
    } else {
        pager_[0] = pager_[1] = Rect{};
    }
    // Botón Jugar; mientras juegas lleva al lado la tecla que devuelve el cursor a la barra.
    const int key_w = play_mode ? Canvas::measure(desktop_key, kFontSmall) + 16 + 8 : 0;
    play_ = {x, panel_.y + 4, 42 + key_w, 42};
    x += play_.w + 4 + 8;
    task_rects_.clear();
    for (size_t i = 0; i < tasks_.size(); ++i) {
        task_rects_.push_back({x, panel_.y + 3, 46, 44});
        x += 48;
    }
    const int right = panel_.x + panel_.w - 4;
    show_ = (!panel || panel->showdesktop) ? Rect{right - 30, panel_.y + 4, 30, 42} : Rect{right, panel_.y, 0, 0};
    const int cw = std::max(Canvas::measure(clock_text(false), kFontBold), Canvas::measure(clock_text(true), kFontSmall)) + 28;
    pclock_ = {show_.x - 4 - cw, panel_.y, cw, kPanelH};
    // Bandeja (de derecha a izquierda): notificaciones, volumen, red, Bluetooth, teclado.
    int tx = pclock_.x - 4;
    for (int i = kTrayItemCount - 1; i >= 0; --i) {
        const bool present = i != kTrayBluetooth || (tray && tray->bt_present);
        if (!present) {
            tray_rects_[i] = Rect{};
            continue;
        }
        tray_rects_[i] = {tx - 32, panel_.y + 4, 32, 42};
        tx -= 34;
    }
    clock_ = pclock_;  // los avisos salen encima del reloj
    const int mh = std::min(600, panel_.y - 24);
    menu_ = {panel_.x, panel_.y - 8 - mh, 700, mh};
    search_ = {menu_.x + 262, menu_.y + 14, menu_.w - 278, 38};
    const int body_top = menu_.y + 70, body_h = menu_.h - 70 - 62;
    sidebar_ = {menu_.x + 10, body_top, 232, body_h};
    sections_[0] = {sidebar_.x, body_top + 6, sidebar_.w, kRow};
    sections_[1] = {sidebar_.x, body_top + 6 + kRow + 4, sidebar_.w, kRow};
    list_ = {menu_.x + 252, body_top + 6, menu_.w - 252 - 14, ((body_h - 12) / kRow) * kRow};
    footer_switch_ = {menu_.x + 10, menu_.y + menu_.h - 52, 232, kRow};
}

Hit Taskbar::hit_plasma(int mx, int my) const {
    Hit h;
    if (menu_open && menu_.contains(mx, my)) {
        h.kind = HitKind::Menu;
        for (int i = 0; i < 2; ++i) {
            if (query.empty() && sections_[i].contains(mx, my)) return {HitKind::Section, i};
        }
        if (footer_switch_.contains(mx, my)) return {HitKind::Switch, 0};
        if (list_.contains(mx, my)) {
            const int idx = (my - list_.y) / kRow + scroll;
            if (idx >= 0 && idx < int(filtered_.size())) return {HitKind::MenuItem, idx};
        }
        return h;
    }
    if (kickoff_.contains(mx, my)) return {HitKind::Start, -1};
    if (play_.contains(mx, my)) return {HitKind::Play, 0};
    for (int i = 0; i < kTrayItemCount; ++i) {
        if (tray_rects_[i].w > 0 && tray_rects_[i].contains(mx, my)) return {HitKind::Tray, i};
    }
    for (int i = 0; i < 2; ++i) {
        if (pager_[i].w > 0 && pager_[i].contains(mx, my)) return {HitKind::Pager, i};
    }
    for (size_t i = 0; i < task_rects_.size(); ++i) {
        if (task_rects_[i].contains(mx, my)) return {HitKind::Task, int(i)};
    }
    if (show_.w > 0 && show_.contains(mx, my)) return {HitKind::ShowDesktop, 0};
    if (panel_.contains(mx, my)) h.kind = HitKind::Taskbar;
    return h;
}

void Taskbar::draw_plasma_panel() {
    const int ox = panel_.x - kShadow, oy = panel_.y - kShadow;
    Canvas c(panel_.w + kShadow * 2, panel_.h + kShadow * 2);
    c.panel(kShadow, kShadow, float(panel_.w), float(panel_.h), 12.0f, kPlasmaPanel);
    auto L = [&](const Rect& r) { return Rect{r.x - ox, r.y - oy, r.w, r.h}; };

    const Rect k = L(kickoff_);
    if (menu_open) c.fill(float(k.x), float(k.y), float(k.w), float(k.h), 0x33FFFFFFu, 8.0f);
    else if (hover.kind == HitKind::Start) c.fill(float(k.x), float(k.y), float(k.w), float(k.h), 0x1FFFFFFFu, 8.0f);
    if (const Icon* ic = icon_of(panel ? panel->kickoff_icon : -1)) c.icon(*ic, k.x + 5.0f, k.y + 5.0f, 32.0f);
    else start_logo(c, k.x + k.w * 0.5f, k.y + k.h * 0.5f, 24.0f);

    static const wchar_t* kDesk[] = {L"GTA", L"KDE"};
    for (int i = 0; i < 2; ++i) {
        if (pager_[i].w <= 0) continue;
        const Rect p = L(pager_[i]);
        const bool hov = hover.kind == HitKind::Pager && hover.index == i;
        if (i == 0) c.fill(float(p.x), float(p.y), float(p.w), float(p.h), kPlasmaAccent, 4.0f);
        c.fill(p.x + 1.0f, p.y + 1.0f, p.w - 2.0f, p.h - 2.0f, i == 0 ? 0xFF2C3E55u : (hov ? 0x33FFFFFFu : 0x1AFFFFFFu), 3.0f);
        c.text(p.x, p.y, p.w, p.h, kDesk[i], i == 0 ? kWhite : kDim, kFontSmall, DT_CENTER | DT_VCENTER);
    }

    {
        const Rect p = L(play_);
        if (play_mode) c.fill(float(p.x), float(p.y), float(p.w), float(p.h), 0x330C8EFFu, 8.0f);
        else if (hover.kind == HitKind::Play) c.fill(float(p.x), float(p.y), float(p.w), float(p.h), 0x1FFFFFFFu, 8.0f);
        icon_gamepad(c, p.x + 21.0f, p.y + p.h * 0.5f, play_mode);
        if (play_mode) {
            // Tecla con borde, como un keycap: "pulsa Insert para usar la barra".
            const int kw = p.w - 42 - 8;
            const float kx = float(p.x + 42), ky = float(p.y + 10), kh = float(p.h - 20);
            c.fill(kx, ky, float(kw), kh, 0xCCFFFFFFu, 5.0f);
            c.fill(kx + 1.0f, ky + 1.0f, float(kw) - 2.0f, kh - 3.0f, 0xFF2A2E32u, 4.0f);
            c.text(int(kx), int(ky), kw, int(kh) - 1, desktop_key, kWhite, kFontSmall, DT_CENTER | DT_VCENTER);
        }
        c.fill(float(p.x + p.w + 3), float(p.y + 10), 1.0f, float(p.h - 20), 0x33FFFFFFu);
    }
    for (size_t i = 0; i < tasks_.size() && i < task_rects_.size(); ++i) {
        const PanelTask& t = tasks_[i];
        const Rect r = L(task_rects_[i]);
        const bool hov = hover.kind == HitKind::Task && hover.index == int(i);
        if (t.active) c.fill(float(r.x), float(r.y), float(r.w), float(r.h), 0x2EFFFFFFu, 8.0f);
        else if (hov) c.fill(float(r.x), float(r.y), float(r.w), float(r.h), 0x1AFFFFFFu, 8.0f);
        const Icon* ic = t.is_switch ? icon_of(panel ? panel->switch_icon : -1) : icon_of(t.app);
        const std::wstring name = t.title.empty() && apps && t.app >= 0 && size_t(t.app) < apps->size() ? (*apps)[size_t(t.app)] : t.title;
        app_icon(c, ic, name, r.x + 7.0f, r.y + 5.0f, 32.0f, t.all_minimized ? 0.55f : 1.0f, t.is_switch && !ic ? L"⌂" : nullptr);
        if (!t.slots.empty()) {
            const float w = t.active ? 18.0f : 6.0f;
            c.fill(r.x + (r.w - w) * 0.5f, float(r.y + r.h - 4), w, 3.0f, t.active ? kPlasmaAccent : 0xA6FFFFFFu, 1.5f);
        }
    }

    for (int i = 0; i < kTrayItemCount; ++i) {
        if (tray_rects_[i].w <= 0) continue;
        const Rect r = L(tray_rects_[i]);
        if (hover.kind == HitKind::Tray && hover.index == i) c.fill(float(r.x), float(r.y), float(r.w), float(r.h), 0x1FFFFFFFu, 6.0f);
        const float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f;
        switch (i) {
            case kTrayLayout:
                c.text(r.x, r.y, r.w, r.h, tray ? tray->layout : std::wstring(L"es"), kTrayFg, kFontNormal, DT_CENTER | DT_VCENTER);
                break;
            case kTrayBluetooth: icon_bluetooth(c, cx, cy, tray && tray->bt_on); break;
            case kTrayNetwork: icon_network(c, cx, cy, tray ? tray->net : 0, tray ? tray->wifi_signal : 0); break;
            case kTrayVolume: icon_speaker(c, cx, cy, tray ? tray->volume : 50, tray && tray->muted); break;
            case kTrayNotifications:
                icon_bell(c, cx, cy);
                if (notifications > 0) c.fill(cx + 3.0f, cy - 9.0f, 7.0f, 7.0f, kPlasmaAccent, 3.5f);
                break;
            default: break;
        }
    }

    const Rect ck = L(pclock_);
    c.text(ck.x, ck.y + 6, ck.w, 20, clock_text(false), kWhite, kFontBold, DT_CENTER | DT_VCENTER);
    c.text(ck.x, ck.y + 26, ck.w, 18, clock_text(true), 0xD9FFFFFFu, kFontSmall, DT_CENTER | DT_VCENTER);

    if (show_.w > 0) {
        const Rect s = L(show_);
        if (hover.kind == HitKind::ShowDesktop) c.fill(float(s.x), float(s.y), float(s.w), float(s.h), 0x1FFFFFFFu, 6.0f);
        c.fill(s.x + 9.0f, s.y + 13.0f, 12.0f, 16.0f, 0xCCFFFFFFu, 2.0f);
        c.fill(s.x + 10.5f, s.y + 14.5f, 9.0f, 13.0f, kPlasmaPanel | 0xFF000000u, 1.0f);
    }
    Layer l = make_layer(ox, oy, panel_.w + kShadow * 2, panel_.h + kShadow * 2, c);
    publish(kLayerDock, std::move(l));
}

void Taskbar::draw_plasma_tooltip() {
    std::wstring text;
    Rect anchor;
    if (hover.kind == HitKind::Task && hover.index >= 0 && size_t(hover.index) < tasks_.size()) {
        const PanelTask& t = tasks_[size_t(hover.index)];
        text = t.title;
        if (text.empty() && apps && t.app >= 0 && size_t(t.app) < apps->size()) text = (*apps)[size_t(t.app)];
        if (t.slots.size() > 1) text += L" (" + std::to_wstring(t.slots.size()) + L" ventanas)";
        anchor = task_rects_[size_t(hover.index)];
    } else if (hover.kind == HitKind::Pager && hover.index >= 0 && hover.index < 2) {
        text = hover.index == 0 ? L"Escritorio GTA" : L"Escritorio normal (KDE)";
        anchor = pager_[hover.index];
    } else if (hover.kind == HitKind::ShowDesktop) {
        text = L"Mostrar escritorio";
        anchor = show_;
    } else if (hover.kind == HitKind::Play) {
        text = play_mode ? L"Jugando: pulsa " + desktop_key + L" para usar la barra y las ventanas"
                         : L"Jugar: mueve al personaje (" + desktop_key + L" vuelve al escritorio)";
        anchor = play_;
    } else if (hover.kind == HitKind::Tray && hover.index >= 0 && hover.index < kTrayItemCount) {
        anchor = tray_rects_[hover.index];
        switch (hover.index) {
            case kTrayLayout: text = L"Distribución del teclado: " + (tray ? tray->layout : std::wstring(L"es")); break;
            case kTrayBluetooth: text = tray && tray->bt_on ? L"Bluetooth activado (clic para apagar)" : L"Bluetooth desactivado (clic para encender)"; break;
            case kTrayNetwork:
                if (!tray || tray->net == 0) text = L"Sin conexión de red";
                else text = (tray->net == 1 ? L"Conectado por cable: " : L"Wi-Fi: ") + tray->net_name;
                break;
            case kTrayVolume:
                if (!tray || tray->volume < 0) text = L"Volumen";
                else if (tray->muted) text = L"Silenciado (clic para activar el sonido)";
                else text = L"Volumen: " + std::to_wstring(tray->volume) + L"% (rueda para cambiarlo, clic para silenciar)";
                break;
            case kTrayNotifications:
                text = notifications > 0 ? std::to_wstring(notifications) + L" notificaciones (clic para ver la última)" : L"Sin notificaciones";
                break;
            default: break;
        }
    }
    if (text.empty()) {
        set_visible(kLayerTooltip, false);
        return;
    }
    const int tw = std::min(460, Canvas::measure(text, kFontNormal) + 28), th = 32;
    const int x = std::clamp(anchor.x + anchor.w / 2 - tw / 2, 8, screen_w - tw - 8);
    const int y = panel_.y - 10 - th;
    Canvas c(tw + kShadow * 2, th + kShadow * 2);
    c.panel(kShadow, kShadow, float(tw), float(th), 8.0f, kPlasmaMenu);
    c.text(kShadow + 14, kShadow, tw - 28, th, text, kWhite, kFontNormal, DT_VCENTER | DT_CENTER | DT_END_ELLIPSIS);
    Layer l = make_layer(x - kShadow, y - kShadow, tw + kShadow * 2, th + kShadow * 2, c);
    publish(kLayerTooltip, std::move(l));
}

void Taskbar::draw_kickoff() {
    const int ox = menu_.x - kShadow, oy = menu_.y - kShadow;
    Canvas c(menu_.w + kShadow * 2, menu_.h + kShadow * 2);
    auto L = [&](const Rect& r) { return Rect{r.x - ox, r.y - oy, r.w, r.h}; };
    const int mx = kShadow, my = kShadow;
    c.panel(float(mx), float(my), float(menu_.w), float(menu_.h), 12.0f, kPlasmaMenu);

    // Cabecera: foto y nombre del usuario + buscador.
    const std::wstring user = panel && !panel->user.empty() ? panel->user : L"Usuario";
    if (const Icon* face = icon_of(panel ? panel->face_icon : -1)) c.icon(*face, mx + 14.0f, my + 13.0f, 42.0f, 1.0f, 21.0f);
    else app_icon(c, nullptr, user, mx + 14.0f, my + 13.0f, 42.0f);
    c.text(mx + 66, my + 14, 186, 40, user, kWhite, kFontBig, DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    const Rect s = L(search_);
    c.fill(float(s.x), float(s.y), float(s.w), float(s.h), query.empty() ? 0x33FFFFFFu : kPlasmaAccent, 6.0f);
    c.fill(s.x + 1.0f, s.y + 1.0f, s.w - 2.0f, s.h - 2.0f, 0xFF1A1A1Cu, 5.0f);
    c.fill(s.x + 12.0f, s.y + 11.0f, 13.0f, 13.0f, 0xCCFFFFFFu, 6.5f);
    c.fill(s.x + 14.0f, s.y + 13.0f, 9.0f, 9.0f, 0xFF1A1A1Cu, 4.5f);
    c.fill(s.x + 22.0f, s.y + 23.0f, 6.0f, 2.5f, 0xCCFFFFFFu, 1.2f);
    if (query.empty()) c.text(s.x + 36, s.y, s.w - 46, s.h, L"Buscar…", 0x80FFFFFFu, kFontNormal, DT_VCENTER | DT_LEFT);
    else c.text(s.x + 36, s.y, s.w - 46, s.h, query + L"|", kWhite, kFontNormal, DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    c.fill(float(mx), float(my + 66), float(menu_.w), 1.0f, 0x1FFFFFFFu);

    // Barra lateral (como Kickoff): Favoritos / Todas las aplicaciones.
    static const wchar_t* kSections[] = {L"Favoritos", L"Todas las aplicaciones"};
    for (int i = 0; i < 2; ++i) {
        const Rect r = L(sections_[i]);
        const bool sel = query.empty() && section == i;
        const bool hov = hover.kind == HitKind::Section && hover.index == i;
        if (sel) c.fill(float(r.x), float(r.y), float(r.w), float(r.h), 0x26FFFFFFu, 6.0f);
        else if (hov) c.fill(float(r.x), float(r.y), float(r.w), float(r.h), 0x14FFFFFFu, 6.0f);
        if (i == 0) {  // estrella sencilla
            c.fill(r.x + 14.0f, r.y + 13.0f, 14.0f, 14.0f, query.empty() && sel ? kPlasmaAccent : 0xCCFFFFFFu, 3.0f);
        } else {       // cuadrícula
            for (int q = 0; q < 4; ++q) c.fill(r.x + 14.0f + (q % 2) * 8.0f, r.y + 13.0f + (q / 2) * 8.0f, 6.0f, 6.0f, 0xCCFFFFFFu, 1.5f);
        }
        c.text(r.x + 40, r.y, r.w - 48, r.h, kSections[i], query.empty() ? kWhite : kDim, kFontNormal, DT_VCENTER | DT_LEFT);
    }
    c.fill(float(sidebar_.x - ox + sidebar_.w + 4), float(sidebar_.y - oy), 1.0f, float(sidebar_.h), 0x1FFFFFFFu);

    // Lista de aplicaciones.
    const Rect lr = L(list_);
    const int rows = visible_rows();
    for (int r = 0; r < rows; ++r) {
        const int idx = scroll + r;
        if (idx >= int(filtered_.size())) break;
        const int app = filtered_[idx];
        const std::wstring name = app < 0 ? std::wstring(L"Terminal") : (*apps)[size_t(app)];
        const int y = lr.y + r * kRow;
        const bool hov = hover.kind == HitKind::MenuItem && hover.index == idx;
        const bool sel = idx == selected && !query.empty();
        if (hov) c.fill(float(lr.x), float(y), float(lr.w), kRow - 2.0f, 0x1FFFFFFFu, 6.0f);
        else if (sel) c.fill(float(lr.x), float(y), float(lr.w), kRow - 2.0f, 0x330C8EFFu, 6.0f);
        app_icon(c, app < 0 ? nullptr : icon_of(app), name, lr.x + 8.0f, y + 4.0f, 30.0f, 1.0f, app < 0 ? L">_" : nullptr);
        c.text(lr.x + 48, y, lr.w - 56, kRow - 2, name, kWhite, kFontNormal, DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    }
    if (filtered_.empty()) {
        c.text(lr.x, lr.y + 20, lr.w, 30, query.empty() && section == 0 ? L"No hay favoritos" : L"Sin resultados", kDim,
               kFontNormal, DT_VCENTER | DT_CENTER);
    }
    const int total = int(filtered_.size());
    if (total > rows) {
        const float track = float(rows * kRow);
        const float th = std::max(28.0f, track * rows / total);
        const float ty = lr.y + (track - th) * scroll / float(std::max(1, total - rows));
        c.fill(float(lr.x + lr.w + 4), ty, 4.0f, th, 0x59FFFFFFu, 2.0f);
    }

    // Pie: volver al escritorio normal.
    c.fill(float(mx), float(my + menu_.h - 62), float(menu_.w), 1.0f, 0x1FFFFFFFu);
    const Rect f = L(footer_switch_);
    if (hover.kind == HitKind::Switch) c.fill(float(f.x), float(f.y), float(f.w), float(f.h), 0x1FFFFFFFu, 6.0f);
    if (const Icon* ic = icon_of(panel ? panel->switch_icon : -1)) c.icon(*ic, f.x + 10.0f, f.y + 8.0f, 24.0f);
    c.text(f.x + 42, f.y, f.w - 50, f.h, L"Escritorio normal", kWhite, kFontNormal, DT_VCENTER | DT_LEFT);

    Layer l = make_layer(ox, oy, menu_.w + kShadow * 2, menu_.h + kShadow * 2, c);
    publish(kLayerMenu, std::move(l));
}


}  // namespace ui
