// ui_preview.cpp — vista previa de la interfaz del modo escritorio sin GTA (herramienta de
// desarrollo). Usa el mismo src/ui.cpp del plugin; lo compila y ejecuta scripts/ui_preview.py.
//   ui_preview <nombres.txt> <iconos.bin> <salida_dir> <menu 0/1> <consulta> <hover: none|start|win0|item3>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "ui.h"

int main(int argc, char** argv) {
    if (argc < 7) return 2;
    std::vector<std::wstring> names;
    std::ifstream nf(argv[1]);
    for (std::string line; std::getline(nf, line);) names.push_back(ui::widen(line.c_str()));
    std::vector<ui::Icon> icons;
    if (FILE* f = std::fopen(argv[2], "rb")) {
        uint32_t head[4];
        if (std::fread(head, 16, 1, f) == 1) {
            std::vector<uint8_t> flags(head[2]);
            std::fread(flags.data(), 1, flags.size(), f);
            for (uint32_t i = 0; i < head[2]; ++i) {
                ui::Icon px(48 * 48);
                std::fread(px.data(), 4, px.size(), f);
                if (!flags[i]) px.clear();
                icons.push_back(px);
            }
        }
        std::fclose(f);
    }
    auto find = [&](const wchar_t* n) {
        for (size_t i = 0; i < names.size(); ++i) if (names[i] == n) return int(i);
        return -1;
    };
    ui::Taskbar bar;
    bar.shown = true;
    bar.apps = &names;
    bar.icons = &icons;
    bar.apps_generation = 2;
    bar.menu_open = std::atoi(argv[4]) != 0;
    bar.query = ui::widen(argv[5]);
    static ui::PanelInfo panel;
    if (argc > 7 && std::string(argv[7]) == "plasma") {
        bar.plasma = true;
        panel.valid = true;
        panel.user = L"Iago Rodríguez";
        for (const wchar_t* n : {L"Dolphin", L"Firefox", L"Steam", L"chiaki-ng", L"Discord", L"Konsole"}) {
            if (find(n) >= 0) panel.pinned.push_back(find(n));
        }
        bar.panel = &panel;
        bar.section = argc > 8 ? std::atoi(argv[8]) : 0;
        bar.play_mode = argc > 9 && std::string(argv[9]) == "play";
        static ui::TrayInfo tray;
        tray.valid = true; tray.volume = 58; tray.net = 1; tray.bt_present = true; tray.bt_on = true; tray.layout = L"es";
        bar.tray = &tray;
    }
    bar.windows.push_back({0, L"nota-gta.txt — KWrite", find(L"KWrite"), false, false});
    bar.windows.push_back({1, L"Downloads — Dolphin", find(L"Dolphin"), true, false});
    bar.windows.push_back({2, L"Konsole", find(L"Konsole"), false, true});
    bar.update();  // primera pasada: layout
    std::string hv = argv[6];
    if (hv == "start") bar.hover = {ui::HitKind::Start, -1};
    else if (hv.rfind("win", 0) == 0) bar.hover = {ui::HitKind::Window, std::atoi(hv.c_str() + 3)};
    else if (hv.rfind("item", 0) == 0) bar.hover = {ui::HitKind::MenuItem, std::atoi(hv.c_str() + 4)};
    else if (hv.rfind("task", 0) == 0) bar.hover = {ui::HitKind::Task, std::atoi(hv.c_str() + 4)};
    bar.toast("Abriendo Dolphin…", GetTickCount64());
    bar.update();
    for (int id = 0; id < ui::kLayerCount; ++id) {
        ui::Layer l;
        uint64_t v = ~0ull;
        ui::fetch_layer(id, v, l);
        if (!l.visible) continue;
        char path[512];
        std::snprintf(path, sizeof(path), "%s/layer%d_%d_%d_%d_%d.bgra", argv[3], id, l.x, l.y, l.w, l.h);
        FILE* o = std::fopen(path, "wb");
        std::fwrite(l.pixels.data(), 4, l.pixels.size(), o);
        std::fclose(o);
    }
    return 0;
}
