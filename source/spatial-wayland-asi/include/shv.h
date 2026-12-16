// shv.h — interfaz mínima con ScriptHookV.dll sin el SDK oficial.
//
// ScriptHookV exporta funciones C++ con decoración MSVC. MinGW (g++) usa decoración
// Itanium y no puede enlazar contra ScriptHookV.lib, así que sdk/ScriptHookV.def genera
// con dlltool una biblioteca de importación que asocia estos símbolos C ("shv_*") con los
// nombres MSVC exactos. El cargador de Windows/Wine carga ScriptHookV.dll antes que el
// .asi, igual que con el SDK oficial.
#pragma once

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <type_traits>

extern "C" {
using ShvScriptMain = void (*)();
using ShvKeyboardHandler = void (*)(DWORD key, WORD repeats, BYTE scan_code, BOOL is_extended,
                                    BOOL is_with_alt, BOOL was_down_before, BOOL is_up_now);
using ShvPresentCallback = void (*)(void* swap_chain);

void shv_scriptRegister(HMODULE module, ShvScriptMain script_main);
void shv_scriptUnregister(HMODULE module);
void shv_keyboardHandlerRegister(ShvKeyboardHandler handler);
void shv_keyboardHandlerUnregister(ShvKeyboardHandler handler);
void shv_scriptWait(DWORD milliseconds);
void shv_nativeInit(uint64_t hash);
void shv_nativePush64(uint64_t value);
uint64_t* shv_nativeCall();
void shv_presentCallbackRegister(ShvPresentCallback callback);
void shv_presentCallbackUnregister(ShvPresentCallback callback);
}

// Vector3 tal como lo devuelven los nativos de RAGE (cada float ocupa 8 bytes).
struct alignas(8) Vector3 {
    float x;
    uint32_t pad_x;
    float y;
    uint32_t pad_y;
    float z;
    uint32_t pad_z;
};
static_assert(sizeof(Vector3) == 24, "Vector3 de RAGE debe medir 24 bytes");

namespace shv {

template <typename T>
inline void push(T value) {
    static_assert(sizeof(T) <= sizeof(uint64_t), "argumento nativo demasiado grande");
    static_assert(std::is_trivially_copyable_v<T>, "argumento nativo no trivial");
    uint64_t raw = 0;
    std::memcpy(&raw, &value, sizeof(T));
    shv_nativePush64(raw);
}

// Llama a un nativo por su hash. Los float se empaquetan en los 32 bits bajos, los
// punteros y enteros se extienden con ceros, como hace nativeCaller.h del SDK.
template <typename R, typename... Args>
inline R invoke(uint64_t hash, Args... args) {
    shv_nativeInit(hash);
    (push(args), ...);
    if constexpr (std::is_void_v<R>) {
        shv_nativeCall();
    } else {
        R result;
        std::memcpy(&result, shv_nativeCall(), sizeof(R));
        return result;
    }
}

}  // namespace shv
