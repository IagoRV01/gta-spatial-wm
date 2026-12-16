#!/usr/bin/env python3
"""Simulador del lado GTA de /dev/shm/gta_wayland_ipc (pruebas sin el juego).

Hace lo mismo que SpatialWayland.asi pero en Python puro: latido del cliente, consumo del
triple buffer (exporta PNG) y envío de eventos por la cola SPSC. Layout: docs/ARCHITECTURE.md
y source/spatial-wayland-asi/include/gta_wayland_ipc.h (versión 1).

Uso (secuencia de pasos, el latido se mantiene entre pasos):
    shm_probe.py status
    shm_probe.py run "focus 0" "motion 0 0.5 0.5" "click 0 0.5 0.5" "type 0 hola" \
                     "key 0 enter" "sleep 0.5" "frame 0 ../frames/x.png" "spawn" "close 0" ...
"""
import mmap
import os
import struct
import sys
import time
import zlib

PATH = "/dev/shm/gta_wayland_ipc"
MAGIC = 0x4C575447
SLOT_TABLE, SLOT_SIZE = 0x1000, 512
RING, RING_HDR, RING_CAP, EV_SIZE = 0x2000, 128, 1024, 32
PIXELS, FRAME_HDR, BUF_STRIDE, BUFS = 0x10000, 64, 8298496, 3
TB_MASK, TB_NEW = 3, 4
NO_SLOT = 0xFFFFFFFF
EV = dict(motion=1, button=2, axis=3, key=4, focus=5, spawn=6, close=7, resize=8, leave=9)
BTN = dict(left=0x110, right=0x111, middle=0x112)
STATE = {0: "FREE", 1: "PENDING", 2: "MAPPED"}

# Scancodes PS/2 set 1 (posiciones físicas, iguales en teclado US y ES para estas teclas).
SC = {c: s for s, row in ((0x10, "qwertyuiop"), (0x1E, "asdfghjkl"), (0x2C, "zxcvbnm")) for c, s in
      zip(row, range(s, s + len(row)))}
SC.update({str(d): 0x02 + (d - 1) for d in range(1, 10)})
SC.update({"0": 0x0B, " ": 0x39, "enter": 0x1C, "esc": 0x01, "backspace": 0x0E, "tab": 0x0F,
           "lshift": 0x2A, "lctrl": 0x1D, "-": 0x35, ".": 0x34, ",": 0x33})
EXT = {"up": 0x48, "down": 0x50, "left": 0x4B, "right": 0x4D, "ralt": 0x38, "home": 0x47, "end": 0x4F}


class Ipc:
    def __init__(self):
        fd = os.open(PATH, os.O_RDWR)
        self.m = mmap.mmap(fd, 0)
        os.close(fd)
        magic, version = struct.unpack_from("<II", self.m, 0)
        if magic != MAGIC:
            raise SystemExit(f"magic inválido {magic:#x} (¿compositor arrancando?)")
        if version != 1:
            raise SystemExit(f"versión IPC {version} no soportada")

    def u32(self, off):
        return struct.unpack_from("<I", self.m, off)[0]

    def put32(self, off, v):
        struct.pack_into("<I", self.m, off, v & 0xFFFFFFFF)

    def heartbeat(self):
        struct.pack_into("<Q", self.m, 96, int(time.monotonic() * 1000) | 1)

    def slot_off(self, i):
        return SLOT_TABLE + i * SLOT_SIZE

    def slot_info(self, i):
        o = self.slot_off(i)
        state, gen, mid, back, front, seq, w, h, flags, frames = struct.unpack_from("<10I", self.m, o)
        title = bytes(self.m[o + 48:o + 304]).split(b"\0")[0].decode("utf-8", "replace")
        app = bytes(self.m[o + 304:o + 432]).split(b"\0")[0].decode("utf-8", "replace")
        return dict(state=state, gen=gen, mid=mid, back=back, front=front, w=w, h=h, flags=flags,
                    frames=frames, title=title, app_id=app)

    def push(self, kind, slot=NO_SLOT, x=0.0, y=0.0, code=0, value=0, delta=0.0):
        head, tail = self.u32(RING), self.u32(RING + 64)
        if (head - tail) & 0xFFFFFFFF >= RING_CAP:
            raise SystemExit("cola de eventos llena")
        off = RING + RING_HDR + (head & (RING_CAP - 1)) * EV_SIZE
        struct.pack_into("<IIffIifI", self.m, off, kind, slot, x, y, code, value, delta,
                         int(time.monotonic() * 1000) & 0xFFFFFFFF)
        self.put32(RING, head + 1)  # x86: las escrituras previas son visibles antes (TSO)

    def consume(self, i):
        """Consume el frame más reciente como haría el plugin; devuelve (w, h, bgra) o None."""
        o = self.slot_off(i)
        front = self.u32(o + 16) & TB_MASK
        mid = self.u32(o + 8)
        if mid & TB_NEW:
            # Python no tiene exchange atómico sobre mmap: lectura + escritura. La ventana de
            # carrera con el swap del compositor es de microsegundos (aceptable en una sonda
            # de pruebas; el plugin real usa __atomic_exchange_n).
            mid = self.u32(o + 8)
            self.put32(o + 8, front)
            front = mid & TB_MASK
            self.put32(o + 16, front)
        base = PIXELS + (i * BUFS + front) * BUF_STRIDE
        w, h, stride = struct.unpack_from("<III", self.m, base)
        if not w or not h:
            return None
        data = bytes(self.m[base + FRAME_HDR: base + FRAME_HDR + stride * h])
        return w, h, stride, data


def write_png(path, w, h, stride, bgra):
    raw = bytearray()
    for y in range(h):
        row = bgra[y * stride:y * stride + w * 4]
        rgba = bytearray(row)
        rgba[0::4], rgba[2::4] = row[2::4], row[0::4]
        raw += b"\0" + rgba
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b"")
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "wb") as f:
        f.write(png)


def key_event(ipc, slot, name, pressed):
    if name in EXT:
        code = EXT[name] | 0x100
    else:
        code = SC[name]
    ipc.push(EV["key"], slot, code=code, value=1 if pressed else 0)


def status(ipc):
    h = struct.unpack_from("<QQQIIII", ipc.m, 80)
    print(f"session={h[0]:#x} compositor_hb={h[1]} client_hb={h[2]} pid={h[3]} focused={h[4]:#x} attached={h[5]}")
    for i in range(8):
        s = ipc.slot_info(i)
        if s["state"]:
            print(f"slot {i}: {STATE[s['state']]} gen={s['gen']} {s['w']}x{s['h']} frames={s['frames']} "
                  f"tb(back={s['back']} mid={s['mid']:#x} front={s['front']}) title={s['title']!r} app={s['app_id']!r}")


def step(ipc, cmd):
    a = cmd.split()
    op = a[0]
    if op == "status":
        status(ipc)
    elif op == "sleep":
        end = time.monotonic() + float(a[1])
        while time.monotonic() < end:
            ipc.heartbeat()
            time.sleep(0.05)
    elif op == "wait-mapped":  # wait-mapped <n> <timeout>
        n, end = int(a[1]), time.monotonic() + float(a[2])
        while time.monotonic() < end:
            ipc.heartbeat()
            if sum(ipc.slot_info(i)["state"] == 2 for i in range(8)) >= n:
                return
            time.sleep(0.1)
        raise SystemExit(f"timeout esperando {n} ventanas mapeadas")
    elif op == "focus":
        ipc.push(EV["focus"], int(a[1]) if a[1] != "none" else NO_SLOT)
    elif op == "motion":
        ipc.push(EV["motion"], int(a[1]), float(a[2]), float(a[3]))
    elif op == "click":  # click slot u v [boton]
        s, u, v = int(a[1]), float(a[2]), float(a[3])
        btn = BTN[a[4]] if len(a) > 4 else BTN["left"]
        ipc.push(EV["motion"], s, u, v)
        ipc.push(EV["button"], s, code=btn, value=1)
        ipc.push(EV["button"], s, code=btn, value=0)
    elif op == "scroll":  # scroll slot pasos
        ipc.push(EV["axis"], int(a[1]), code=0, delta=float(a[2]))
    elif op == "type":  # type slot texto (minúsculas, dígitos, espacio)
        s = int(a[1])
        for ch in " ".join(a[2:]):
            key_event(ipc, s, ch, True)
            key_event(ipc, s, ch, False)
    elif op == "key":  # key slot nombre  | key slot ctrl+a
        s = int(a[1])
        names = a[2].split("+")
        mods = [("lctrl" if n == "ctrl" else "lshift" if n == "shift" else n) for n in names[:-1]]
        for n in mods:
            key_event(ipc, s, n, True)
        key_event(ipc, s, names[-1], True)
        key_event(ipc, s, names[-1], False)
        for n in reversed(mods):
            key_event(ipc, s, n, False)
    elif op == "sc":  # sc slot 0x27 [ext]  -> pulsa y suelta un scancode set 1 arbitrario
        code = int(a[2], 16) | (0x100 if len(a) > 3 and a[3] == "ext" else 0)
        ipc.push(EV["key"], int(a[1]), code=code, value=1)
        ipc.push(EV["key"], int(a[1]), code=code, value=0)
    elif op == "spawn":
        ipc.push(EV["spawn"], code=0)
    elif op == "close":
        ipc.push(EV["close"], int(a[1]))
    elif op == "resize":
        ipc.push(EV["resize"], int(a[1]), code=int(a[2]), value=int(a[3]))
    elif op == "leave":
        ipc.push(EV["leave"])
    elif op == "frame":  # frame slot ruta.png
        s = int(a[1])
        got = None
        for _ in range(40):
            ipc.heartbeat()
            got = ipc.consume(s)
            if got:
                break
            time.sleep(0.05)
        if not got:
            raise SystemExit(f"slot {s}: sin frame")
        w, h, stride, data = got
        write_png(a[2], w, h, stride, data)
        print(f"frame slot {s}: {w}x{h} -> {a[2]}")
    else:
        raise SystemExit(f"paso desconocido: {cmd}")
    ipc.heartbeat()


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    ipc = Ipc()
    if sys.argv[1] == "status":
        status(ipc)
        return 0
    if sys.argv[1] == "run":
        for cmd in sys.argv[2:]:
            step(ipc, cmd)
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main())
