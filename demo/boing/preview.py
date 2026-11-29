"""Кадр BOING.ELF для модели растеризатора: ramg.bin и dl.bin — те же, что пишет boing.c.
py -3 -I boing_preview.py outdir [x y rot]"""
import math
import struct
import sys
from pathlib import Path

SW, SH, BALL, RADIUS = 1024, 768, 200, 99.0
BG_ADDR, BALL_ADDR, PAL0 = 0x000000, 0x018000, 0x022000
WALL_X0, WALL_CELL, WALL_NX, WALL_Y0, WALL_NY, FLOOR_Y1, FLOOR_ROWS = 96, 52, 16, 36, 10, 748, 5


def bg():
    bits = bytearray(SW // 8 * SH)

    def dot(x, y):
        if 0 <= x < SW and 0 <= y < SH:
            bits[y * (SW // 8) + (x >> 3)] |= 0x80 >> (x & 7)

    def line(x0, y0, x1, y1):
        dx, dy = abs(x1 - x0), abs(y1 - y0)
        sx = 1 if x0 < x1 else -1
        sy = 1 if y0 < y1 else -1
        err = dx - dy
        while True:
            for ox in (0, 1):
                for oy in (0, 1):
                    dot(x0 + ox, y0 + oy)
            if x0 == x1 and y0 == y1:
                break
            e2 = 2 * err
            if e2 > -dy:
                err -= dy
                x0 += sx
            if e2 < dx:
                err += dx
                y0 += sy

    wx1 = WALL_X0 + WALL_NX * WALL_CELL
    wy1 = WALL_Y0 + WALL_NY * WALL_CELL
    for i in range(WALL_NX + 1):
        line(WALL_X0 + i * WALL_CELL, WALL_Y0, WALL_X0 + i * WALL_CELL, wy1)
    for j in range(WALL_NY + 1):
        line(WALL_X0, WALL_Y0 + j * WALL_CELL, wx1, WALL_Y0 + j * WALL_CELL)
    for i in range(WALL_NX + 1):
        xt = WALL_X0 + i * WALL_CELL
        xb = SW // 2 + int((xt - SW // 2) * 1.42)
        line(xt, wy1, xb, FLOOR_Y1)
    for k in range(1, FLOOR_ROWS + 1):
        t = (k / FLOOR_ROWS) ** 1.5
        y = wy1 + int(t * (FLOOR_Y1 - wy1))
        spread = 1.0 + 0.42 * (y - wy1) / (FLOOR_Y1 - wy1)
        half = int((wx1 - WALL_X0) // 2 * spread)
        line(SW // 2 - half, y, SW // 2 + half, y)
    return bytes(bits)


def ball():
    tilt = -17.0 * math.pi / 180.0
    ct, st = math.cos(tilt), math.sin(tilt)
    out = bytearray(BALL * BALL)
    for py in range(BALL):
        for px in range(BALL):
            dx = (px + 0.5 - BALL / 2) / RADIUS
            dy = (py + 0.5 - BALL / 2) / RADIUS
            r2 = dx * dx + dy * dy
            v = 0
            if r2 <= 1.0:
                z = math.sqrt(1.0 - r2)
                x1 = dx * ct - dy * st
                y1 = dx * st + dy * ct
                lat = math.asin(max(-1.0, min(1.0, y1)))
                lon = math.atan2(x1, z)
                band = min(7, max(0, int((lat + math.pi / 2) / math.pi * 8)))
                step = int(math.floor((lon + math.pi) / (2 * math.pi) * 128)) & 127
                v = 1 + (step & 15) + 16 * (band & 1)
            out[py * BALL + px] = v
    return bytes(out)


def palette(rot):
    e = [0] * 34
    for p in range(2):
        for i in range(16):
            red = ((((i + rot) & 15) >> 3) ^ p) & 1
            e[1 + i + 16 * p] = 0xFF00 if red else 0xFFFF
    return struct.pack("<34H", *e)


def dl(x, y, pal):
    def v2f(px, py):
        return 0x40000000 | ((px & 0x7FFF) << 15) | (py & 0x7FFF)

    w = [
        0x02000000 | (170 << 16) | (170 << 8) | 170, 0x26000007, 0x27000004,
        0x05000000, 0x01000000 | BG_ADDR,
        0x07000000 | (1 << 19) | ((128 & 0x3FF) << 9) | (768 & 0x1FF),
        0x28000000 | (((128 >> 10) & 3) << 2) | ((768 >> 9) & 3),
        0x08000000 | ((1024 & 0x1FF) << 9) | (768 & 0x1FF),
        0x29000000 | (((1024 >> 9) & 3) << 2) | ((768 >> 9) & 3),
        0x04000000 | (170 << 16) | 170, 0x1F000001, v2f(0, 0), 0x21000000,
        0x05000001, 0x01000000 | BALL_ADDR,
        0x07000000 | (15 << 19) | ((BALL & 0x3FF) << 9) | (BALL & 0x1FF), 0x28000000,
        0x08000000 | ((BALL & 0x1FF) << 9) | (BALL & 0x1FF), 0x29000000,
        0x2A000000 | pal, 0x1F000001,
        0x04000000, 0x10000000 | 110, v2f((x + 34) * 16, (y + 18) * 16),
        0x04FFFFFF, 0x10000000 | 255, v2f(x * 16, y * 16), 0x21000000, 0x00000000,
    ]
    return struct.pack("<%dI" % len(w), *w)


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    x, y, rot = (int(a) for a in sys.argv[2:5]) if len(sys.argv) >= 5 else (300, 300, 3)
    ram = bytearray(3 * 1024 * 1024)
    b = bg()
    ram[BG_ADDR:BG_ADDR + len(b)] = b
    bl = ball()
    ram[BALL_ADDR:BALL_ADDR + len(bl)] = bl
    p = palette(rot)
    ram[PAL0:PAL0 + len(p)] = p
    (out / "ramg.bin").write_bytes(ram)
    (out / "dl.bin").write_bytes(dl(x, y, PAL0))
    print("ok", out)


if __name__ == "__main__":
    main()
