# SPDX-License-Identifier: GPL-2.0-or-later
"""Compares speech encoded by a real AMBE chip with speech encoded by our software, both decoded by the same decoder.
Unpaired: the two groups need not be the same words, only the same speaker, so it measures overall level and tone.

  chip_compare.py [--label NAME] CHIP_GLOB SOFT_GLOB [SOFT_GLOB ...]      (quote the globs)

CHIP_GLOB: *_radio_*.wav (the radio's AMBE, decoded). SOFT_GLOB: *_tx_ab.wav (the left channel is what was sent, decoded),
or a mono WAV. Each SOFT_GLOB is reported against the chip group. Standard library only."""
import cmath, glob, math, statistics, struct, sys, wave

N = 256
BANDS = [(100, 300), (300, 600), (600, 1000), (1000, 1500), (1500, 2000), (2000, 2500), (2500, 3000), (3000, 3600)]


def fft(a):
    n = len(a)
    if n == 1:
        return a
    e, o = fft(a[0::2]), fft(a[1::2])
    t = [cmath.exp(-2j * math.pi * k / n) * o[k] for k in range(n // 2)]
    return [e[k] + t[k] for k in range(n // 2)] + [e[k] - t[k] for k in range(n // 2)]


WIN = [0.5 - 0.5 * math.cos(2 * math.pi * i / N) for i in range(N)]


def read(path):
    w = wave.open(path)
    n, ch = w.getnframes(), w.getnchannels()
    x = struct.unpack('<%dh' % (n * ch), w.readframes(n))
    return list(x[0::2]) if ch == 2 else list(x)


def analyse(path):
    x = read(path)
    db = [10 * math.log10(max(1e-9, sum(v * v for v in x[i:i + 160]) / 160 / 32768 ** 2)) for i in range(0, len(x) - 159, 160)]
    if len(db) < 50:
        return None
    top = max(db)
    act = [i for i, d in enumerate(db) if d > top - 25]
    if len(act) < 40:
        return None
    level = [db[i] for i in act]
    e = [0.0] * len(BANDS)
    for f in act[::3]:
        s = x[f * 160:f * 160 + N]
        if len(s) < N:
            continue
        sp = fft([complex(v * WIN[i], 0) for i, v in enumerate(s)])
        for k in range(N // 2):
            hz = k * 8000 / N
            for b, (lo, hi) in enumerate(BANDS):
                if lo <= hz < hi:
                    e[b] += abs(sp[k]) ** 2 / (hi - lo)
    if min(e) <= 0:
        return None
    ref = sum(e[1:3]) / 2                     # relative to 300-1000 Hz
    tone = [10 * math.log10(v / ref) for v in e]
    blocks = [statistics.mean(level[i:i + 25]) for i in range(0, max(1, len(level) - 24), 25)]
    return dict(level=statistics.mean(level), stdev=statistics.pstdev(level), top=top,
                spread=max(blocks) - min(blocks), tone=tone, secs=len(x) / 8000)


def group(pattern):
    out = []
    for f in sorted(glob.glob(pattern)):
        r = analyse(f)
        if r:
            out.append(r)
    return out


def mean(g, key):
    return statistics.mean(r[key] for r in g)


def tone(g):
    return [statistics.mean(r['tone'][b] for r in g) for b in range(len(BANDS))]


if __name__ == '__main__':
    args = sys.argv[1:]
    chip = group(args[0])
    if not chip:
        raise SystemExit('no chip recordings match ' + args[0])
    ct = tone(chip)
    print('%-26s %3s %8s %7s %7s  %s' % ('group', 'n', 'level', 'stdev', 'blocks', 'tone dB re 300-1000 Hz: ' + ' '.join('%4d' % b[0] for b in BANDS)))


    def row(name, g, t):
        print('%-26s %3d %8.1f %7.1f %7.1f  %23s %s' % (name[-26:], len(g), mean(g, 'level'), mean(g, 'stdev'), mean(g, 'spread'), '',
                                                        ' '.join('%4.0f' % v for v in t)))


    row('REAL CHIP', chip, ct)
    for p in args[1:]:
        g = group(p)
        if not g:
            print(p[-26:], 'no files')
            continue
        t = tone(g)
        row(p, g, t)
        print('%-26s %3s %+8.1f %+7.1f %7s  %23s %s' % ('   minus chip', '', mean(g, 'level') - mean(chip, 'level'),
                                                        mean(g, 'stdev') - mean(chip, 'stdev'), '', '',
                                                        ' '.join('%+4.0f' % (a - b) for a, b in zip(t, ct))))
