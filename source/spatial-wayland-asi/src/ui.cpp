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
// Colores (ARGB sin premultiplicar) y lienzo por software
// ---------------------------------------------------------------------------------------

constexpr uint32_t kAccent = 0xFF3D9BFFu;
constexpr uint32_t kWhite = 0xFFFFFFFFu;
constexpr uint32_t kDim = 0x99FFFFFFu;
constexpr uint32_t kPanel = 0xF21C1F2Bu;

uint32_t tile_color(const std::wstring& name) {
    static const uint32_t kPalette[] = {0xFF3D7BE0u, 0xFF2EA36Fu, 0xFFD9822Bu, 0xFFB5489Cu,
                                        0xFF8E5BD9u, 0xFFD14D4Du, 0xFF1FA2B8u, 0xFF6C8A2Eu};
    uint32_t h = 2166136261u;
    for (wchar_t c : name) h = (h ^ uint32_t(c)) * 16777619u;
    return kPalette[h % (sizeof(kPalette) / sizeof(kPalette[0]))];
}

enum Font { kFontNormal, kFontSmall, kFontBold, kFontCount };

class Canvas {
public:
    Canvas(int w, int h) : w_(w), h_(h), px_(size_t(w) * size_t(h), 0u) {}
    int w() const { return w_; }
    int h() const { return h_; }
    std::vector<uint32_t>& pixels() { return px_; }

    // Rectángulo relleno con esquinas redondeadas y antialias (color ARGB sin premultiplicar).
    void fill(float x, float y, float w, float h, uint32_t argb, float radius = 0.0f) {
        const float a = float(argb >> 24) / 255.0f;
        if (a <= 0.0f || w <= 0.0f || h <= 0.0f) return;
        const float r = float((argb >> 16) & 0xFF), g = float((argb >> 8) & 0xFF), b = float(argb & 0xFF);
        const int x0 = std::max(0, int(std::floor(x))), y0 = std::max(0, int(std::floor(y)));
        const int x1 = std::min(w_, int(std::ceil(x + w))), y1 = std::min(h_, int(std::ceil(y + h)));
        const float cx = x + w * 0.5f, cy = y + h * 0.5f, hw = w * 0.5f, hh = h * 0.5f;
        radius = std::min(radius, std::min(hw, hh));
        for (int py = y0; py < y1; ++py) {
            for (int px = x0; px < x1; ++px) {
                float cov = 1.0f;
                // Cobertura del píxel: caja redondeada (SDF) o recorte de bordes fraccionarios.
                const float qx = std::fabs(px + 0.5f - cx) - hw + radius;
                const float qy = std::fabs(py + 0.5f - cy) - hh + radius;
                const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
                const float dist = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - radius;
                cov = std::clamp(0.5f - dist, 0.0f, 1.0f);
                if (cov > 0.0f) blend(px, py, r, g, b, a * cov);
            }
        }
    }

    // Texto con GDI (cobertura en escala de grises) compuesto en el color pedido.
    void text(int x, int y, int w, int h, const std::wstring& s, uint32_t argb, Font font, UINT format);

private:
    void blend(int px, int py, float r, float g, float b, float a) {
        uint32_t& d = px_[size_t(py) * size_t(w_) + size_t(px)];
        const float k = 1.0f - a;
        const float db = float(d & 0xFF), dg = float((d >> 8) & 0xFF), dr = float((d >> 16) & 0xFF),
                    da = float(d >> 24);
        const uint32_t ob = uint32_t(std::lround(b * a + db * k));
        const uint32_t og = uint32_t(std::lround(g * a + dg * k));
        const uint32_t orr = uint32_t(std::lround(r * a + dr * k));
        const uint32_t oa = uint32_t(std::lround(255.0f * a + da * k));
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
        // Primera fuente instalada de la lista (en Proton suele haber Noto Sans del sistema).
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
        g_gdi.fonts[kFontSmall] = make(13, FW_NORMAL);
        g_gdi.fonts[kFontBold] = make(15, FW_BOLD);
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
    bi.bmiHeader.biHeight = -g_gdi.h;  // de arriba abajo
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

void letter_tile(Canvas& c, int x, int y, int size, const std::wstring& name, const wchar_t* forced = nullptr) {
    c.fill(float(x), float(y), float(size), float(size), tile_color(name), 6.0f);
    std::wstring letter = forced ? forced : (name.empty() ? L"?" : std::wstring(1, wchar_t(std::towupper(name[0]))));
    c.text(x, y, size, size, letter, kWhite, kFontBold, DT_CENTER | DT_VCENTER);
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

constexpr int kMenuW = 460;
constexpr int kMenuH = 620;
constexpr int kListTop = 96;
constexpr int kRowH = 40;
constexpr int kToastW = 420;
constexpr int kToastH = 44;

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

bool any_visible() {
    for (int i = 0; i < kLayerCount; ++i) {
        if (layer_visible(i)) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------------------
// Barra de tareas
// ---------------------------------------------------------------------------------------

int Taskbar::visible_rows() const { return std::max(1, (menu_.h - kListTop - 12) / kRowH); }

void Taskbar::toast(const char* utf8, uint64_t now_ms) {
    toast_text_ = widen(utf8);
    toast_until_ = now_ms + 4000;
}

void Taskbar::filter() {
    if (query != last_query_ || apps.size() != last_app_count_) {
        if (query != last_query_) {
            scroll = 0;
            selected = 0;
        }
        last_query_ = query;
        last_app_count_ = apps.size();
        filtered_.clear();
        const std::wstring q = lower(query);
        if (q.empty() || lower(L"Terminal").find(q) != std::wstring::npos) filtered_.push_back(-1);
        for (size_t i = 0; i < apps.size(); ++i) {
            if (q.empty() || lower(apps[i]).find(q) != std::wstring::npos) filtered_.push_back(int(i));
        }
    }
    const int n = int(filtered_.size());
    selected = std::clamp(selected, 0, std::max(0, n - 1));
    const int rows = visible_rows();
    if (selected < scroll) scroll = selected;
    if (selected >= scroll + rows) scroll = selected - rows + 1;
    scroll = std::clamp(scroll, 0, std::max(0, n - rows));
}

void Taskbar::layout() {
    bar_ = {0, screen_h - kHeight, screen_w, kHeight};
    start_ = {6, bar_.y + 4, 44, 40};
    clock_ = {screen_w - 112, bar_.y, 104, kHeight};
    const int x0 = start_.x + start_.w + 8;
    const int avail = clock_.x - 10 - x0;
    const int n = int(windows.size());
    const int bw = n > 0 ? std::min(220, (avail - (n - 1) * 4) / n) : 0;
    window_buttons_.clear();
    for (int i = 0; i < n; ++i) window_buttons_.push_back({x0 + i * (bw + 4), bar_.y + 4, bw, 40});
    const int mh = std::min(kMenuH, screen_h - kHeight - 16);
    menu_ = {6, bar_.y - 8 - mh, kMenuW, mh};
    list_ = {menu_.x + 12, menu_.y + kListTop, menu_.w - 24, visible_rows() * kRowH};
}

Hit Taskbar::hit(int mx, int my) const {
    Hit h;
    if (!shown) return h;
    if (menu_open && menu_.contains(mx, my)) {
        h.kind = HitKind::Menu;
        if (list_.contains(mx, my)) {
            const int row = (my - list_.y) / kRowH + scroll;
            if (row >= 0 && row < int(filtered_.size())) {
                h.kind = HitKind::MenuItem;
                h.index = row;
            }
        }
        return h;
    }
    if (!bar_.contains(mx, my)) return h;
    h.kind = HitKind::Taskbar;
    if (start_.contains(mx, my)) {
        h.kind = HitKind::Start;
        return h;
    }
    for (size_t i = 0; i < window_buttons_.size() && i < windows.size(); ++i) {
        if (window_buttons_[i].contains(mx, my)) {
            h.kind = HitKind::Window;
            h.index = int(windows[i].slot);
            return h;
        }
    }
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
    hash_bytes(h, query.data(), query.size() * sizeof(wchar_t));
    hash_bytes(h, toast_text_.data(), toast_text_.size() * sizeof(wchar_t));
    for (const TaskWindow& w : windows) {
        hash_val(h, w.slot);
        hash_val(h, w.focused);
        hash_val(h, w.minimized);
        hash_bytes(h, w.title.data(), w.title.size() * sizeof(wchar_t));
    }
    hash_val(h, apps.size());
    for (const std::wstring& a : apps) hash_bytes(h, a.data(), a.size() * sizeof(wchar_t));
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
    draw_taskbar();
    if (menu_open) draw_menu();
    else set_visible(kLayerMenu, false);
    if (toast_shown_) draw_toast();
    else set_visible(kLayerToast, false);
}

void Taskbar::draw_taskbar() {
    Canvas c(bar_.w, bar_.h);
    c.fill(0, 0, float(bar_.w), float(bar_.h), 0xE6151822u);
    c.fill(0, 0, float(bar_.w), 1, 0x26FFFFFFu);
    auto local = [&](const Rect& r) { return Rect{r.x - bar_.x, r.y - bar_.y, r.w, r.h}; };

    // Inicio: logotipo de cuatro cuadrados.
    const Rect s = local(start_);
    if (menu_open) c.fill(float(s.x), float(s.y), float(s.w), float(s.h), 0x33FFFFFFu, 6.0f);
    else if (hover.kind == HitKind::Start) c.fill(float(s.x), float(s.y), float(s.w), float(s.h), 0x22FFFFFFu, 6.0f);
    const float lx = float(s.x) + s.w * 0.5f - 10.0f, ly = float(s.y) + s.h * 0.5f - 10.0f;
    for (int i = 0; i < 4; ++i) c.fill(lx + (i % 2) * 11.0f, ly + (i / 2) * 11.0f, 9.0f, 9.0f, kAccent, 1.5f);

    for (size_t i = 0; i < windows.size() && i < window_buttons_.size(); ++i) {
        const TaskWindow& w = windows[i];
        const Rect b = local(window_buttons_[i]);
        const bool hov = hover.kind == HitKind::Window && hover.index == int(w.slot);
        const uint32_t bg = w.focused ? 0x30FFFFFFu : (hov ? 0x22FFFFFFu : 0x0FFFFFFFu);
        c.fill(float(b.x), float(b.y), float(b.w), float(b.h), bg, 6.0f);
        letter_tile(c, b.x + 8, b.y + 7, 26, w.title);
        c.text(b.x + 42, b.y, b.w - 50, b.h, w.title.empty() ? L"(sin título)" : w.title,
               w.minimized ? kDim : kWhite, kFontNormal, DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
        if (w.focused) c.fill(b.x + b.w * 0.3f, float(b.y + b.h - 3), b.w * 0.4f, 3.0f, kAccent, 1.5f);
        else if (!w.minimized) c.fill(b.x + b.w * 0.5f - 8.0f, float(b.y + b.h - 3), 16.0f, 3.0f, 0x88FFFFFFu, 1.5f);
    }

    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t hhmm[16], date[32];
    swprintf(hhmm, 16, L"%02u:%02u", t.wHour, t.wMinute);
    swprintf(date, 32, L"%02u/%02u/%04u", t.wDay, t.wMonth, t.wYear);
    const Rect k = local(clock_);
    c.text(k.x, k.y + 5, k.w, 20, hhmm, kWhite, kFontNormal, DT_RIGHT | DT_VCENTER);
    c.text(k.x, k.y + 24, k.w, 18, date, kDim, kFontSmall, DT_RIGHT | DT_VCENTER);

    Layer l;
    l.x = bar_.x;
    l.y = bar_.y;
    l.w = bar_.w;
    l.h = bar_.h;
    l.pixels = std::move(c.pixels());
    l.visible = true;
    publish(kLayerTaskbar, std::move(l));
}

void Taskbar::draw_menu() {
    Canvas c(menu_.w, menu_.h);
    c.fill(0, 0, float(menu_.w), float(menu_.h), kPanel, 10.0f);
    // Buscador
    c.fill(16, 16, float(menu_.w - 32), 40, 0x1FFFFFFFu, 8.0f);
    c.fill(16, 54, float(menu_.w - 32), 2, kAccent, 1.0f);
    if (query.empty()) {
        c.text(30, 16, menu_.w - 60, 40, L"Escribe para buscar aplicaciones", 0x80FFFFFFu, kFontNormal, DT_VCENTER | DT_LEFT);
    } else {
        c.text(30, 16, menu_.w - 60, 40, query + L"|", kWhite, kFontNormal, DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    }
    wchar_t label[64];
    if (query.empty()) swprintf(label, 64, L"Aplicaciones");
    else swprintf(label, 64, L"Resultados (%d)", int(filtered_.size()));
    c.text(20, 66, menu_.w - 40, 24, label, kDim, kFontSmall, DT_VCENTER | DT_LEFT);

    const int rows = visible_rows();
    const int lx = list_.x - menu_.x, ly = list_.y - menu_.y;
    for (int r = 0; r < rows; ++r) {
        const int idx = scroll + r;
        if (idx >= int(filtered_.size())) break;
        const int app = filtered_[idx];
        const std::wstring name = app < 0 ? std::wstring(L"Terminal") : apps[size_t(app)];
        const int y = ly + r * kRowH;
        const bool hov = hover.kind == HitKind::MenuItem && hover.index == idx;
        if (idx == selected && !query.empty()) c.fill(float(lx), float(y), float(list_.w), kRowH - 2.0f, 0x2E3D9BFFu, 6.0f);
        if (hov) c.fill(float(lx), float(y), float(list_.w), kRowH - 2.0f, 0x22FFFFFFu, 6.0f);
        letter_tile(c, lx + 8, y + 5, 28, name, app < 0 ? L">" : nullptr);
        c.text(lx + 46, y, list_.w - 56, kRowH - 2, name, kWhite, kFontNormal, DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    }
    if (filtered_.empty()) {
        c.text(lx, ly, list_.w, kRowH, L"Sin resultados", kDim, kFontNormal, DT_VCENTER | DT_CENTER);
    }
    const int total = int(filtered_.size());
    if (total > rows) {  // barra de desplazamiento
        const float track = float(rows * kRowH);
        const float th = std::max(24.0f, track * rows / total);
        const float ty = ly + (track - th) * scroll / float(std::max(1, total - rows));
        c.fill(float(menu_.w - 10), ty, 4.0f, th, 0x66FFFFFFu, 2.0f);
    }

    Layer l;
    l.x = menu_.x;
    l.y = menu_.y;
    l.w = menu_.w;
    l.h = menu_.h;
    l.pixels = std::move(c.pixels());
    l.visible = true;
    publish(kLayerMenu, std::move(l));
}

void Taskbar::draw_toast() {
    Canvas c(kToastW, kToastH);
    c.fill(0, 0, kToastW, kToastH, kPanel, 8.0f);
    c.fill(0, 8, 3, kToastH - 16, kAccent, 1.5f);
    c.text(14, 0, kToastW - 24, kToastH, toast_text_, kWhite, kFontNormal, DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
    Layer l;
    l.x = screen_w - kToastW - 12;
    l.y = screen_h - kHeight - 12 - kToastH;
    l.w = kToastW;
    l.h = kToastH;
    l.pixels = std::move(c.pixels());
    l.visible = true;
    publish(kLayerToast, std::move(l));
}

}  // namespace ui
