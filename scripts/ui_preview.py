"""Vista previa de la interfaz del modo escritorio sobre una captura de GTA, sin lanzar el juego.

Compila scripts/ui_preview.cpp con src/ui.cpp (MinGW), lo ejecuta y compone las capas.
Uso: python scripts/ui_preview.py <fondo.png> <salida.png> [menu 0/1] [consulta] [hover]
Necesita debug/ui_names.txt y debug/ui_icons.bin (catálogo real copiado de la BC-250).
"""
import glob, os, subprocess, sys
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ASI = os.path.join(ROOT, "source", "spatial-wayland-asi")
OUT = os.path.join(ROOT, "debug", "ui_preview")
EXE = os.path.join(OUT, "ui_preview.exe")
bg, dst = sys.argv[1], sys.argv[2]
menu = sys.argv[3] if len(sys.argv) > 3 else "0"
query = sys.argv[4] if len(sys.argv) > 4 else ""
hover = sys.argv[5] if len(sys.argv) > 5 else "none"
extra = sys.argv[6:]
os.makedirs(OUT, exist_ok=True)
subprocess.run(["x86_64-w64-mingw32-g++", "-std=c++20", "-O2", "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX",
                "-I" + os.path.join(ASI, "include"), os.path.join(ROOT, "scripts", "ui_preview.cpp"),
                os.path.join(ASI, "src", "ui.cpp"), "-o", EXE, "-lgdi32", "-static"], check=True)
for f in glob.glob(os.path.join(OUT, "*.bgra")):
    os.remove(f)
subprocess.run([EXE, os.path.join(ROOT, "debug", "ui_names.txt"), os.path.join(ROOT, "debug", "ui_icons.bin"),
                OUT, menu, query, hover] + extra, check=True)
img = Image.open(bg).convert("RGBA")
for f in sorted(glob.glob(os.path.join(OUT, "*.bgra"))):
    _, x, y, w, h = os.path.basename(f)[:-5].split("_")
    x, y, w, h = int(x), int(y), int(w), int(h)
    raw = open(f, "rb").read()
    layer = Image.frombuffer("RGBA", (w, h), raw, "raw", "BGRA", 0, 1)
    # Premultiplicado -> recto para alpha_composite de PIL.
    px = layer.load()
    data = [(min(255, r * 255 // a), min(255, g * 255 // a), min(255, b * 255 // a), a) if a else (0, 0, 0, 0)
            for (r, g, b, a) in layer.get_flattened_data()]
    layer = Image.new("RGBA", (w, h)); layer.putdata(data)
    img.alpha_composite(layer, (x, y))
img.convert("RGB").save(dst)
print("ok", dst)
