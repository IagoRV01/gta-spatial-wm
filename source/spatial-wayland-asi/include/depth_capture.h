// depth_capture.h — buffer de profundidad de la escena de GTA para que el mundo (personaje,
// coches, edificios) tape las ventanas como a cualquier objeto del juego.
//
// Se enganchan OMSetRenderTargets(+AndUAVs) y ClearDepthStencilView en las vtables de los
// contextos D3D11 (inmediato y diferidos: GTA graba la escena en varios hilos). En cada frame
// se cuenta cuántas veces se usa cada depth-stencil; en Present se elige el del tamaño del
// back buffer más usado (la profundidad principal) y se crea una vista para leerla.
#pragma once

#include <d3d11.h>

#include <cstdint>

namespace depth_capture {

// Hilo de render, en cada Present (antes de dibujar). Instala los ganchos la primera vez.
void on_present(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t width, uint32_t height);

// Vista de la profundidad de la escena del frame actual (nullptr si no se encontró).
ID3D11ShaderResourceView* srv();
uint32_t sample_count();  // 1 = sin MSAA
bool reversed();          // profundidad invertida (cerca = 1), la de GTA V

// Mientras es true, los ganchos ignoran las llamadas (las del propio plugin en Present).
void set_internal(bool internal);

void release();
// Restaura las vtables (solo en una descarga explícita de la DLL).
void uninstall();

}  // namespace depth_capture
