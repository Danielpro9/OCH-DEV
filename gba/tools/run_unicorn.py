#!/usr/bin/env python3
"""Runs the GBA prototype ROM on the Unicorn CPU emulator (no PPU, no BIOS)
and saves what the screen would show as PNGs: a smoke test, not an emulator.

    run_unicorn.py <rom.gba> <out prefix> [frames] [script]

VCOUNT advances on every read (so vblank waits finish), TM0 counts 1 tick a
1024 instructions (~16384 Hz at ~1 instruction a cycle), KEYINPUT follows the
script: "START@3,UP@20-60,RIGHT@60-80" (ranges in vblanks).
Saved: <prefix>_<frame>.png for the frames listed in SNAP below and the last.
"""
import struct
import sys
from unicorn import Uc, UcError, UC_ARCH_ARM, UC_MODE_ARM, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_HOOK_BLOCK
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_SP, UC_ARM_REG_CPSR
from PIL import Image

rom = open(sys.argv[1], "rb").read()
prefix = sys.argv[2]
frames_wanted = int(sys.argv[3]) if len(sys.argv) > 3 else 40
script = sys.argv[4] if len(sys.argv) > 4 else "START@3"
KEYS = {"A": 0, "B": 1, "SELECT": 2, "START": 3, "RIGHT": 4, "LEFT": 5, "UP": 6, "DOWN": 7, "R": 8, "L": 9}
plan = []
for item in script.split(","):
    name, rng = item.split("@")
    a, _, b = rng.partition("-")
    plan.append((KEYS[name], int(a), int(b) if b else int(a) + 1))

mu = Uc(UC_ARCH_ARM, UC_MODE_ARM)
mu.mem_map(0x00000000, 0x4000)
mu.mem_map(0x02000000, 0x40000)
mu.mem_map(0x03000000, 0x8000)
mu.mem_map(0x04000000, 0x1000)
mu.mem_map(0x05000000, 0x1000)
mu.mem_map(0x06000000, 0x18000)
mu.mem_map(0x07000000, 0x1000)
romsize = (len(rom) + 0xFFFF) & ~0xFFFF
mu.mem_map(0x08000000, romsize)
mu.mem_write(0x08000000, rom)

state = {"insns": 0, "vcount": 0, "frame": 0, "frame_insns": [], "last_flip": 0, "vblanks": 0}


def on_block(uc, addr, size, ud):
    thumb = uc.reg_read(UC_ARM_REG_CPSR) & 0x20
    state["insns"] += size // (2 if thumb else 4)


def on_read(uc, access, addr, size, value, ud):
    if addr == 0x04000006:
        state["vcount"] = (state["vcount"] + 1) % 228
        if state["vcount"] == 160:
            state["vblanks"] += 1
        uc.mem_write(0x04000006, struct.pack("<H", state["vcount"]))
    elif addr == 0x04000100:
        uc.mem_write(0x04000100, struct.pack("<H", (state["insns"] // 1024) & 0xFFFF))
    elif addr == 0x04000130:
        keys = 0x3FF
        for bit, a, b in plan:
            if a <= state["vblanks"] < b:
                keys &= ~(1 << bit)
        uc.mem_write(0x04000130, struct.pack("<H", keys))


SNAP = {2, 6, 10, 20, 40, 60, 80, 100, 140, 200}


def snapshot(uc, tag):
    disp = struct.unpack("<H", uc.mem_read(0x04000000, 2))[0]
    pa = struct.unpack("<h", uc.mem_read(0x04000020, 2))[0]
    page = 0x0600A000 if disp & 0x10 else 0x06000000
    pal = struct.unpack("<256H", uc.mem_read(0x05000000, 512))
    opal = struct.unpack("<256H", uc.mem_read(0x05000200, 512))
    vram = uc.mem_read(page, 240 * 160)
    rgb = lambda c: ((c & 31) << 3, ((c >> 5) & 31) << 3, ((c >> 10) & 31) << 3)
    img = Image.new("RGB", (240, 160))
    px = img.load()
    scale = 2 if pa == 0x80 else 1
    for y in range(160):
        for x in range(240):
            px[x, y] = rgb(pal[vram[(y // scale) * 240 + x // scale]])
    # 8bpp regular sprites (1D mapping), enough for the HUD.
    oam = uc.mem_read(0x07000000, 1024)
    objs = uc.mem_read(0x06010000, 0x8000)
    for i in range(127, -1, -1):
        a0, a1, a2 = struct.unpack_from("<3H", oam, i * 8)
        if a0 & 0x0300 == 0x0200:
            continue
        size = 16 if (a1 >> 14) == 1 else 8
        ox, oy, tile = a1 & 0x1FF, a0 & 0xFF, a2 & 0x3FF
        for ty in range(size // 8):
            for tx in range(size // 8):
                base = (tile + (ty * (size // 8) + tx) * 2) * 32
                for y in range(8):
                    for x in range(8):
                        c = objs[base + y * 8 + x]
                        sx, sy = ox + tx * 8 + x, oy + ty * 8 + y
                        if c and 0 <= sx < 240 and 0 <= sy < 160:
                            px[sx, sy] = rgb(opal[c])
    img.save(f"{prefix}_{tag}.png")


def on_write(uc, access, addr, size, value, ud):
    if addr == 0x04000000:
        old = struct.unpack("<H", uc.mem_read(0x04000000, 2))[0]
        if (old ^ value) & 0x10:
            state["frame"] += 1
            state["frame_insns"].append(state["insns"] - state["last_flip"])
            state["last_flip"] = state["insns"]
            f = state["frame"]
            if f in SNAP:
                uc.mem_write(0x04000000, struct.pack("<H", value & 0xFFFF))
                snapshot(uc, f)
            if f >= frames_wanted:
                uc.mem_write(0x04000000, struct.pack("<H", value & 0xFFFF))
                snapshot(uc, "last")
                uc.emu_stop()


mu.hook_add(UC_HOOK_BLOCK, on_block)
mu.hook_add(UC_HOOK_MEM_READ, on_read, begin=0x04000000, end=0x040003FF)
mu.hook_add(UC_HOOK_MEM_WRITE, on_write, begin=0x04000000, end=0x04000001)
try:
    mu.emu_start(0x08000000, 0x0FFFFFFF, count=2_000_000_000)
except UcError as e:
    print("CPU error:", e, "pc=%08x" % mu.reg_read(UC_ARM_REG_PC))
fi = state["frame_insns"]
print("frames:", state["frame"], "instructions:", state["insns"])
if fi:
    game = fi[-10:]
    print("last frames, instructions each:", game)
    avg = sum(game) / len(game)
    print("avg %.0f instructions/frame -> ~%.1f fps at 16.78 MHz if ~1.5 cycles/instruction" % (avg, 16.78e6 / (avg * 1.5)))
