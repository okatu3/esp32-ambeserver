# Writes ysf_pc.ico, sizes 16..256, plain Python: a handheld C4FM transceiver on a deep blue field, in homage to the
# radios this program talks to. An original drawing: no maker's name, logo or product is reproduced. The amber display
# shows the four levels of 4-FSK. Run: python make_icon.py  (the .ico is committed; run again only to change the design)
import math
import os
import struct

SIZES = [16, 24, 32, 48, 64, 128, 256]
SS = 4                                   # supersampling for smooth edges

BLUE_TOP, BLUE_BOTTOM = (10, 86, 178), (2, 34, 104)
BODY_TOP, BODY_BOTTOM = (250, 251, 253), (205, 214, 228)
AMBER_TOP, AMBER_BOTTOM = (255, 192, 54), (247, 150, 22)
INK = (28, 36, 54)
GRILLE = (66, 92, 138)
WAVE_LEVELS = [3, 1, 0, 2, 3, 0, 2, 1]   # four-level symbols drawn on the display


def in_rrect(x, y, x0, y0, x1, y1, r):
    cx = min(max(x, x0 + r), x1 - r)
    cy = min(max(y, y0 + r), y1 - r)
    return (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def lerp(a, b, t):
    t = max(0.0, min(1.0, t))
    return tuple(int(round(a[i] + (b[i] - a[i]) * t)) for i in range(3))


def on_wave(u, v):
    x0, x1, y_hi, y_lo, half = 0.355, 0.645, 0.395, 0.505, 0.0135
    if not x0 <= u < x1:
        return False
    n = len(WAVE_LEVELS)
    pos = (u - x0) / (x1 - x0) * n
    seg = int(pos)
    y = lambda s: y_lo + (y_hi - y_lo) * WAVE_LEVELS[s] / 3.0
    if abs(v - y(seg)) <= half:
        return True
    step = half / (x1 - x0) * n                                     # the vertical joins between symbols
    if seg + 1 < n and pos - seg >= 1.0 - step * 2:
        a, b = sorted((y(seg), y(seg + 1)))
        return a - half <= v <= b + half
    return False


def on_arc(u, v, r, half):
    """A radio wave leaving the antenna tip, to the upper right."""
    dx, dy = u - 0.355, v - 0.135
    d = math.hypot(dx, dy)
    a = math.degrees(math.atan2(-dy, dx))
    return abs(d - r) <= half and -26.0 <= a <= 26.0


def pixel(u, v):
    """u, v in 0..1 -> (r, g, b, a)"""
    if not in_rrect(u, v, 0.02, 0.02, 0.98, 0.98, 0.22):
        return (0, 0, 0, 0)
    glow = max(0.0, 1.0 - math.hypot((u - 0.5) / 0.6, (v - 0.42) / 0.6)) ** 2 * 0.28
    bg = lerp(lerp(BLUE_TOP, BLUE_BOTTOM, v), (70, 150, 235), glow)
    if in_rrect(u, v, 0.27, 0.27, 0.73, 0.94, 0.075):               # the body
        if in_rrect(u, v, 0.335, 0.345, 0.665, 0.555, 0.03):        # the display
            return (INK if on_wave(u, v) else lerp(AMBER_TOP, AMBER_BOTTOM, (v - 0.345) / 0.21)) + (255,)
        for y in (0.645, 0.725, 0.805):                             # the speaker grille
            if in_rrect(u, v, 0.355, y - 0.019, 0.645, y + 0.019, 0.019):
                return GRILLE + (255,)
        return lerp(BODY_TOP, BODY_BOTTOM, (v - 0.27) / 0.67) + (255,)
    if in_rrect(u, v, 0.325, 0.105, 0.385, 0.30, 0.03):             # the antenna
        return (250, 251, 253, 255)
    if in_rrect(u, v, 0.60, 0.205, 0.69, 0.30, 0.025):              # the channel knob
        return (205, 214, 228, 255)
    if on_arc(u, v, 0.12, 0.023) or on_arc(u, v, 0.205, 0.023):
        return AMBER_TOP + (255,)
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
            c = [acc[i] / k / (alpha / 255.0) for i in range(3)] if alpha > 0 else [0, 0, 0]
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
    data += bytes(((n + 31) // 32) * 4 * n)                         # AND mask (alpha is used instead)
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
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'ysf_pc.ico')
    open(path, 'wb').write(out)
    print('wrote', path, len(out), 'bytes')


if __name__ == '__main__':
    main()
