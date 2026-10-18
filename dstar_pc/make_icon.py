# Writes dstar_pc.ico: a dark rounded square with a yellow pill (the PTT button), sizes 16..256, plain Python.
# Run: python make_icon.py  (the .ico is committed; run again only to change the design)
import math
import os
import struct

SIZES = [16, 24, 32, 48, 64, 128, 256]
SS = 4                                   # supersampling for smooth edges


def inside_round_rect(x, y, x0, y0, x1, y1, r):
    cx = min(max(x, x0 + r), x1 - r)
    cy = min(max(y, y0 + r), y1 - r)
    return (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def lerp(a, b, t):
    return tuple(int(round(a[i] + (b[i] - a[i]) * t)) for i in range(3))


def pixel(u, v):
    """u, v in 0..1 -> (r, g, b, a)"""
    if not inside_round_rect(u, v, 0.02, 0.02, 0.98, 0.98, 0.22):
        return (0, 0, 0, 0)
    bg = lerp((38, 37, 40), (17, 13, 24), v)                        # dark, a little violet at the bottom
    d = math.hypot((u - 0.5) / 0.62, (v - 0.5) / 0.42)              # warm glow around the pill
    glow = max(0.0, 1.0 - d) ** 2 * 0.22
    bg = lerp(bg, (120, 96, 20), glow)
    if inside_round_rect(u, v, 0.14, 0.31, 0.86, 0.69, 0.19):      # the pill
        return lerp((255, 228, 30), (245, 190, 20), (v - 0.31) / 0.38) + (255,)
    return bg + (255,)


def image(n):
    rows = []
    for y in range(n):
        row = []
        for x in range(n):
            acc = [0, 0, 0, 0]
            for sy in range(SS):
                for sx in range(SS):
                    p = pixel((x + (sx + 0.5) / SS) / n, (y + (sy + 0.5) / SS) / n)
                    a = p[3] / 255.0
                    acc[0] += p[0] * a
                    acc[1] += p[1] * a
                    acc[2] += p[2] * a
                    acc[3] += p[3]
            k = SS * SS
            alpha = acc[3] / k
            if alpha > 0:
                c = [acc[i] / k / (alpha / 255.0) for i in range(3)]
            else:
                c = [0, 0, 0]
            row.append((int(min(255, c[0])), int(min(255, c[1])), int(min(255, c[2])), int(round(alpha))))
        rows.append(row)
    return rows


def bmp_entry(n):
    px = image(n)
    header = struct.pack('<IiiHHIIiiII', 40, n, n * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    data = bytearray()
    for y in range(n - 1, -1, -1):                                  # bottom-up BGRA
        for r, g, b, a in px[y]:
            data += bytes((b, g, r, a))
    mask_row = ((n + 31) // 32) * 4
    data += bytes(mask_row * n)                                     # AND mask (alpha is used instead)
    return header + bytes(data)


def main():
    entries = [bmp_entry(n) for n in SIZES]
    out = bytearray(struct.pack('<HHH', 0, 1, len(SIZES)))
    offset = 6 + 16 * len(SIZES)
    for n, e in zip(SIZES, entries):
        out += struct.pack('<BBBBHHII', n % 256, n % 256, 0, 0, 1, 32, len(e), offset)
        offset += len(e)
    for e in entries:
        out += e
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'dstar_pc.ico')
    open(path, 'wb').write(out)
    print('wrote', path, len(out), 'bytes')


if __name__ == '__main__':
    main()
