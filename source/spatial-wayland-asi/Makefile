# SpatialWayland.asi — compilación cruzada Linux -> Windows x64 con MinGW-w64.
#
#   make            compila ../../target/SpatialWayland.asi (objetos en ../../debug/asi-build)
#   make deps       descarga DirectXMath (se hace solo la primera vez que compilas)
#   make install GTA_DIR="/ruta/a/Grand Theft Auto V"
#   make clean
#
# No necesita el SDK de ScriptHookV: la biblioteca de importación se genera con dlltool
# desde sdk/ScriptHookV.def (nombres MSVC exactos que exporta ScriptHookV.dll).

CROSS    ?= x86_64-w64-mingw32-
CXX      := $(CROSS)g++
DLLTOOL  := $(CROSS)dlltool
STRIP    := $(CROSS)strip

# Estructura del proyecto: objetos temporales en debug/, producto final en target/,
# dependencias externas clonadas en tools/ (todo ignorado por git).
ROOT     := ../..
BUILD    ?= $(ROOT)/debug/asi-build
OUT      ?= $(ROOT)/target
TARGET   := $(OUT)/SpatialWayland.asi
SHV_LIB  := $(BUILD)/libScriptHookV.a

DXMATH_TAG := oct2024
DXMATH_DIR ?= $(ROOT)/tools/DirectXMath

SRCS := src/dllmain.cpp src/config.cpp src/ipc_client.cpp src/rage_math.cpp src/scene.cpp \
        src/renderer.cpp src/input_bridge.cpp src/spatial_manager.cpp src/wallpaper.cpp src/ui.cpp src/depth_capture.cpp
OBJS := $(SRCS:src/%.cpp=$(BUILD)/%.o)
DEPS := $(OBJS:.o=.d)

CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Wno-unknown-pragmas -Wno-missing-field-initializers \
            -Iinclude -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_WIN32_WINNT=0x0A00 \
            -msse4.1 -fno-strict-aliasing -MMD -MP
# DirectXMath oficial delante de los includes del sistema: el <directxmath.h> de
# mingw-w64 es solo un stub con los tipos XMFLOAT* (sin XMMATRIX).
CXXFLAGS += -isystem $(DXMATH_DIR)/Inc
DXMATH_HDR := $(DXMATH_DIR)/Inc/DirectXMath.h

# Todo estático: el .asi solo depende de DLLs del sistema (kernel32, user32, ScriptHookV).
LDFLAGS := -shared -static -static-libgcc -static-libstdc++ -Wl,--subsystem,windows \
           -Wl,--no-insert-timestamp
LDLIBS  := $(SHV_LIB) -luser32 -lkernel32 -lgdi32 -lole32 -luuid

.PHONY: all deps install clean check-layout

all: $(TARGET)

$(BUILD):
	mkdir -p $(BUILD)

$(OUT):
	mkdir -p $(OUT)

$(SHV_LIB): sdk/ScriptHookV.def | $(BUILD)
	$(DLLTOOL) -d $< -l $@

$(DXMATH_HDR):
	git clone --depth 1 --branch $(DXMATH_TAG) https://github.com/microsoft/DirectXMath.git $(DXMATH_DIR)

$(BUILD)/%.o: src/%.cpp | $(BUILD) $(DXMATH_HDR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(TARGET): $(OBJS) $(SHV_LIB) | $(OUT)
	$(CXX) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)
	$(STRIP) --strip-unneeded $@
	@echo "OK -> $@"

# Comprueba los static_assert del layout IPC sin compilar el resto.
check-layout:
	echo '#include "gta_wayland_ipc.h"' | $(CXX) -std=c++20 -Iinclude -x c++ -fsyntax-only -

deps: $(DXMATH_HDR)

install: $(TARGET)
	@test -n "$(GTA_DIR)" || (echo "Uso: make install GTA_DIR=\"/ruta/a/Grand Theft Auto V\""; exit 1)
	@test -f "$(GTA_DIR)/GTA5.exe" || (echo "No se encuentra GTA5.exe en $(GTA_DIR)"; exit 1)
	install -m 644 $(TARGET) "$(GTA_DIR)/SpatialWayland.asi"
	@if [ ! -f "$(GTA_DIR)/SpatialWayland.ini" ]; then install -m 644 SpatialWayland.ini "$(GTA_DIR)/SpatialWayland.ini"; fi
	@echo "Instalado en $(GTA_DIR)"

clean:
	rm -rf $(BUILD) $(TARGET)

-include $(DEPS)
