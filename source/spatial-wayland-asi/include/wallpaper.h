// wallpaper.h — fondo del escritorio plano. La imagen se decodifica con WIC en un hilo
// aparte (sin tirones en el render) y se sube a la GPU desde el hilo de render.
//
// config().wallpaper:
//   auto  → el fondo de KDE Plasma de la pantalla principal (lee
//           ~/.config/plasma-org.kde.plasma.desktop-appletsrc a través de la unidad Z: de Wine)
//   none  → sin imagen (el shader dibuja un degradado)
//   ruta  → PNG/JPEG/BMP/TIFF (ruta de Windows o Z:\ruta\de\linux)
#pragma once

#include <d3d11.h>

#include <cstdint>

namespace wallpaper {

// Hilo de render. Lanza la carga la primera vez (escalada y recortada a width×height, como
// "rellenar" en KDE) y devuelve la vista de la textura cuando está lista; nullptr mientras
// carga o si no hay imagen.
ID3D11ShaderResourceView* get(ID3D11Device* device, uint32_t width, uint32_t height, bool srgb);

// Libera la textura (cambio o cierre del dispositivo). Los píxeles se conservan en RAM.
void release_gpu();

}  // namespace wallpaper
