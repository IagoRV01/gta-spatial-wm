#include "wallpaper.h"

#include <objbase.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "config.h"

namespace wallpaper {
namespace {

// GUID propios: así no depende de que la biblioteca de importación de MinGW los traiga.
const GUID kClsidWicFactory = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
const GUID kIidWicFactory = {0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};
const GUID kFormatPbgra32 = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x10}};

enum State : int { kIdle = 0, kLoading = 1, kReady = 2, kNone = 3 };

std::atomic<int> g_state{kIdle};
std::vector<uint8_t> g_pixels;  // BGRA premultiplicado, escrito por el hilo de carga antes de kReady
uint32_t g_width = 0, g_height = 0;

// Solo hilo de render.
ID3D11Device* g_device = nullptr;
ID3D11Texture2D* g_texture = nullptr;
ID3D11ShaderResourceView* g_srv = nullptr;
bool g_srgb = false;

template <typename T>
void safe_release(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool ends_with_ci(const std::string& s, const char* suffix) {
    const size_t n = std::strlen(suffix);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i) {
        if (std::tolower(static_cast<unsigned char>(s[s.size() - n + i])) != std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

bool is_dir(const std::string& path) {
    const DWORD a = GetFileAttributesA(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// "/usr/share/x" o "file:///home/x%20y.jpg" -> "Z:\usr\share\x" (unidad Z: = / en Wine/Proton).
std::string linux_to_wine(std::string path) {
    if (path.rfind("file://", 0) == 0) path = path.substr(7);
    std::string out;
    for (size_t i = 0; i < path.size(); ++i) {
        if (path[i] == '%' && i + 2 < path.size() && std::isxdigit(static_cast<unsigned char>(path[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(path[i + 2]))) {
            out += char(std::strtol(path.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else {
            out += path[i] == '/' ? '\\' : path[i];
        }
    }
    if (!out.empty() && out[0] == '\\') out = "Z:" + out;
    return out;
}

std::string home_dir() {
    char buf[MAX_PATH] = {};
    // Wine exporta el home de Linux como "\??\Z:\home\usuario".
    DWORD n = GetEnvironmentVariableA("WINEHOMEDIR", buf, sizeof(buf));
    if (n > 0 && n < sizeof(buf)) {
        std::string h = buf;
        if (h.rfind("\\??\\", 0) == 0) h = h.substr(4);
        return h;
    }
    n = GetEnvironmentVariableA("HOME", buf, sizeof(buf));
    if (n > 0 && n < sizeof(buf) && buf[0] == '/') return linux_to_wine(buf);
    return "";
}

// Paquete de fondo de KDE (carpeta con contents/images/WxH.ext): la imagen más adecuada.
std::string pick_from_package(const std::string& dir, uint32_t width, uint32_t height) {
    const std::string images = dir + "\\contents\\images\\";
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((images + "*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return "";
    std::string best;
    long best_score = -1;
    do {
        const std::string name = fd.cFileName;
        if (!(ends_with_ci(name, ".png") || ends_with_ci(name, ".jpg") || ends_with_ci(name, ".jpeg") ||
              ends_with_ci(name, ".bmp"))) {
            continue;
        }
        unsigned w = 0, hh = 0;
        long score = 0;
        if (std::sscanf(name.c_str(), "%ux%u", &w, &hh) == 2) {
            if (w == width && hh == height) score = 1L << 30;
            else if (w >= width && hh >= height) score = (1L << 29) - long(w) * long(hh) / 1024;  // la menor que cubra
            else score = long(w) * long(hh) / 1024;
        }
        if (score > best_score) {
            best_score = score;
            best = images + name;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return best;
}

// Fondo de KDE Plasma de la pantalla 0 (o el primero que haya).
std::string kde_wallpaper(uint32_t width, uint32_t height) {
    const std::string home = home_dir();
    if (home.empty()) {
        log_line("Fondo: no se conoce el home de Linux (WINEHOMEDIR/HOME)");
        return "";
    }
    const std::string file = home + "\\.config\\plasma-org.kde.plasma.desktop-appletsrc";
    FILE* f = std::fopen(file.c_str(), "rb");
    if (!f) {
        log_line("Fondo: no se puede leer %s", file.c_str());
        return "";
    }
    std::map<std::string, int> screen;
    std::map<std::string, std::string> image;
    std::string section, id;
    char line[2048];
    while (std::fgets(line, sizeof(line), f)) {
        const std::string l = trim(line);
        if (l.empty()) continue;
        if (l[0] == '[') {
            section = l;
            id.clear();
            const std::string prefix = "[Containments][";
            if (l.rfind(prefix, 0) == 0) {
                const size_t end = l.find(']', prefix.size());
                if (end != std::string::npos) id = l.substr(prefix.size(), end - prefix.size());
            }
            continue;
        }
        if (id.empty()) continue;
        const size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = l.substr(0, eq), value = l.substr(eq + 1);
        const std::string base = "[Containments][" + id + "]";
        if (section == base && key == "lastScreen") screen[id] = std::atoi(value.c_str());
        if (section == base + "[Wallpaper][org.kde.image][General]" && key == "Image") image[id] = value;
    }
    std::fclose(f);

    std::vector<std::string> candidates;
    for (const auto& [cid, img] : image) {
        auto it = screen.find(cid);
        if (it != screen.end() && it->second == 0) candidates.insert(candidates.begin(), img);
        else candidates.push_back(img);
    }
    for (const std::string& img : candidates) {
        std::string path = linux_to_wine(img);
        if (is_dir(path)) path = pick_from_package(path, width, height);
        if (path.empty() || GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        // WIC de Wine no lee JPEG XL / AVIF / WebP: se prueba el siguiente.
        if (ends_with_ci(path, ".jxl") || ends_with_ci(path, ".avif") || ends_with_ci(path, ".webp")) {
            log_line("Fondo: %s no es compatible (JXL/AVIF/WebP), se prueba otro", path.c_str());
            continue;
        }
        return path;
    }
    log_line("Fondo: no hay ningún fondo de KDE utilizable en %s", file.c_str());
    return "";
}

std::wstring widen(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    w.resize(size_t(n - 1));
    return w;
}

// Decodifica, escala para cubrir width×height (manteniendo el aspecto) y recorta el centro.
bool decode(const std::string& path, uint32_t width, uint32_t height, std::vector<uint8_t>& out) {
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* converter = nullptr;
    bool ok = false;
    HRESULT hr = CoCreateInstance(kClsidWicFactory, nullptr, CLSCTX_INPROC_SERVER, kIidWicFactory,
                                  reinterpret_cast<void**>(&factory));
    UINT iw = 0, ih = 0;
    if (SUCCEEDED(hr)) {
        const std::wstring wpath = widen(path);
        hr = factory->CreateDecoderFromFilename(wpath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                                &decoder);
    }
    if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = frame->GetSize(&iw, &ih);
    if (SUCCEEDED(hr) && (iw == 0 || ih == 0)) hr = E_FAIL;
    UINT sw = 0, sh = 0;
    if (SUCCEEDED(hr)) {
        const double s = std::max(double(width) / iw, double(height) / ih);
        sw = std::max<UINT>(width, UINT(std::ceil(iw * s)));
        sh = std::max<UINT>(height, UINT(std::ceil(ih * s)));
        hr = factory->CreateBitmapScaler(&scaler);
    }
    if (SUCCEEDED(hr)) hr = scaler->Initialize(frame, sw, sh, WICBitmapInterpolationModeFant);
    if (SUCCEEDED(hr)) hr = factory->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr)) {
        hr = converter->Initialize(scaler, kFormatPbgra32, WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom);
    }
    if (SUCCEEDED(hr)) {
        out.assign(size_t(width) * height * 4, 0);
        WICRect rc = {INT((sw - width) / 2), INT((sh - height) / 2), INT(width), INT(height)};
        hr = converter->CopyPixels(&rc, width * 4, UINT(out.size()), out.data());
        ok = SUCCEEDED(hr);
    }
    if (ok) {
        log_line("Fondo: %s (%ux%u -> %ux%u)", path.c_str(), iw, ih, width, height);
    } else {
        log_line("Fondo: no se pudo decodificar %s (hr=0x%08lx)", path.c_str(), static_cast<unsigned long>(hr));
    }
    safe_release(converter);
    safe_release(scaler);
    safe_release(frame);
    safe_release(decoder);
    safe_release(factory);
    if (com) CoUninitialize();
    return ok;
}

void load(uint32_t width, uint32_t height) {
    const char* setting = config().wallpaper;
    std::string path;
    if (_stricmp(setting, "none") == 0) {
        log_line("Fondo: degradado (Wallpaper=none)");
    } else if (_stricmp(setting, "auto") == 0) {
        path = kde_wallpaper(width, height);
    } else {
        path = setting;
        if (!path.empty() && path[0] == '/') path = linux_to_wine(path);
    }
    std::vector<uint8_t> pixels;
    if (!path.empty() && decode(path, width, height, pixels)) {
        g_pixels = std::move(pixels);
        g_width = width;
        g_height = height;
        g_state.store(kReady, std::memory_order_release);
    } else {
        g_state.store(kNone, std::memory_order_release);
    }
}

struct LoadArgs {
    uint32_t width, height;
};

DWORD WINAPI load_thread(LPVOID param) {
    const LoadArgs args = *static_cast<LoadArgs*>(param);
    delete static_cast<LoadArgs*>(param);
    load(args.width, args.height);
    return 0;
}

}  // namespace

ID3D11ShaderResourceView* get(ID3D11Device* device, uint32_t width, uint32_t height, bool srgb) {
    int state = g_state.load(std::memory_order_acquire);
    if (state == kIdle) {
        g_state.store(kLoading, std::memory_order_release);
        HANDLE t = CreateThread(nullptr, 0, load_thread, new LoadArgs{width, height}, 0, nullptr);
        if (t) CloseHandle(t);
        else g_state.store(kNone, std::memory_order_release);
        return nullptr;
    }
    if (state != kReady || !device) return nullptr;
    if (g_srv && (g_device != device || g_srgb != srgb)) release_gpu();
    if (!g_srv) {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = g_width;
        td.Height = g_height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = srgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA data = {};
        data.pSysMem = g_pixels.data();
        data.SysMemPitch = g_width * 4;
        if (FAILED(device->CreateTexture2D(&td, &data, &g_texture)) ||
            FAILED(device->CreateShaderResourceView(g_texture, nullptr, &g_srv))) {
            log_line("Fondo: no se pudo crear la textura %ux%u", g_width, g_height);
            safe_release(g_texture);
            g_state.store(kNone, std::memory_order_release);
            return nullptr;
        }
        g_device = device;
        g_srgb = srgb;
    }
    return g_srv;
}

void release_gpu() {
    safe_release(g_srv);
    safe_release(g_texture);
    g_device = nullptr;
}

}  // namespace wallpaper
