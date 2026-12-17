// dllmain.cpp — punto de entrada de SpatialWayland.asi.
//
// El cargador ASI de ScriptHookV (dinput8.dll) carga este módulo; como importa
// ScriptHookV.dll (biblioteca generada desde sdk/ScriptHookV.def), Windows/Wine carga
// ScriptHookV.dll antes de llamar a DllMain.
#include <windows.h>

#include <dxgi.h>

#include "config.h"
#include "input_bridge.h"
#include "ipc_client.h"
#include "renderer.h"
#include "shv.h"
#include "depth_capture.h"
#include "spatial_manager.h"

namespace {

HMODULE g_module = nullptr;

void script_main() { SpatialManager::instance().run(); }

void on_present(void* swap_chain) { Renderer::instance().on_present(static_cast<IDXGISwapChain*>(swap_chain)); }

void on_keyboard(DWORD key, WORD repeats, BYTE scan_code, BOOL is_extended, BOOL is_with_alt, BOOL was_down_before,
                 BOOL is_up_now) {
    input_bridge::on_keyboard(key, repeats, scan_code, is_extended, is_with_alt, was_down_before, is_up_now);
}

}  // namespace

extern "C" BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    switch (reason) {
        case DLL_PROCESS_ATTACH:
            g_module = instance;
            DisableThreadLibraryCalls(instance);
            load_config(instance);
            shv_scriptRegister(instance, script_main);
            shv_keyboardHandlerRegister(on_keyboard);
            shv_presentCallbackRegister(on_present);
            log_line("Registrado en ScriptHookV (script, teclado y Present)");
            break;

        case DLL_PROCESS_DETACH:
            shv_presentCallbackUnregister(on_present);
            shv_keyboardHandlerUnregister(on_keyboard);
            shv_scriptUnregister(g_module);
            if (reserved == nullptr) {
                input_bridge::remove_keyboard_capture();
                depth_capture::uninstall();
                // Descarga explícita (no fin de proceso): espera a que termine un Present
                // en curso antes de liberar recursos GPU y el mapeo IPC.
                for (int i = 0; i < 200 && Renderer::instance().in_flight() > 0; ++i) Sleep(1);
                if (Renderer::instance().in_flight() == 0) Renderer::instance().shutdown();
                IpcClient::instance().shutdown();
            }
            log_line("SpatialWayland descargado");
            close_log();
            break;

        default:
            break;
    }
    return TRUE;
}
