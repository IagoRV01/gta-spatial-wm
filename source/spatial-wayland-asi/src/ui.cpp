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
    void icon(const Icon& src, float x, float y, float size, float opacity = 1.0f) {
        if (src.size() != size_t(kIconSize) * kIconSize) return;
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
                const float a = acc[3] / 255.0f * opacity;
                if (a <= 0.0f) continue;
                uint32_t& d = px_[size_t(py) * w_ + px];
                const float k = 1.0f - a;
                auto chan = [&](int s, float src_premul) {
                    return uint32_t(std::clamp(src_premul * opacity + float((d >> s) & 0xFF) * k, 0.0f, 255.0f)) << s;
                };
                d = chan(24, acc[3]) | chan(16, acc[2]) | chan(8, acc[1]) | chan(0, acc[0]);
            }
        }
    }

    void text(int x, int y, int w, int h, const std::wstring& s, uint32_t argb, Font font, UINT format);
    static int measure(const std::wstring& s, Font font);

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

int Taskbar::visible_rows() const { return std::max(1, (menu_.h - kGridTop - 12) / kCellH); }

void Taskbar::toast(const char* utf8, uint64_t now_ms) {
    toast_text_ = widen(utf8);
    toast_until_ = now_ms + 5000;
}

void Taskbar::filter() {
    const size_t count = apps ? apps->size() : 0;
    if (query != last_query_ || count != last_app_count_ || apps_generation != last_generation_) {
        if (query != last_query_) {
            scroll = 0;
            selected = 0;
        }
        last_query_ = query;
        last_app_count_ = count;
        last_generation_ = apps_generation;
        filtered_.clear();
        const std::wstring q = lower(query);
        if (q.empty() || lower(L"Terminal").find(q) != std::wstring::npos) filtered_.push_back(-1);
        for (size_t i = 0; i < count; ++i) {
            if (q.empty() || lower((*apps)[i]).find(q) != std::wstring::npos) filtered_.push_back(int(i));
        }
    }
    const int n = int(filtered_.size());
    selected = std::clamp(selected, 0, std::max(0, n - 1));
    const int rows = visible_rows();
    const int total_rows = (n + kCols - 1) / kCols;
    const int sel_row = selected / kCols;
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
    filter();
    layout();
    SYSTEMTIME t;
    GetLocalTime(&t);
    clock_minute_ = t.wHour * 60 + t.wMinute;
    toast_shown_ = !toast_text_.empty() && GetTickCount64() < toast_until_;
    const uint64_t h = state_hash();
    if (published_ && h == last_hash_) return;
    last_hash_ = h;
    published_ = true;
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

}  // namespace ui
