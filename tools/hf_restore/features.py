"""What hf_restore.c measures, for training. Must stay the same as dstar_pc/hf_restore.c."""
import numpy as np

N, HOP, DF = 256, 64, 31.25
BACK = (8, 4, 2, 0)
LOW = np.geomspace(300, 3400, 11)
HIGH = np.array([3400, 4200, 5200, 6300, 7600.])
W8 = .5 - .5 * np.cos(2 * np.pi * np.arange(N) / N)
W16 = .5 - .5 * np.cos(2 * np.pi * np.arange(2 * N) / (2 * N))


def bands(edges, bins):
    f = np.arange(bins) * DF
    return np.stack([np.clip((np.minimum(f + DF / 2, b) - np.maximum(f - DF / 2, a)) / DF, 0, 1)
                     for a, b in zip(edges[:-1], edges[1:])])


B_LOW, B_REF, B_HIGH = bands(LOW, 129), bands([1000, 3400.], 129)[0], bands(HIGH, 257)


def db(e):
    return 10 * np.log10(e + 1e-9)


def power(x, n, win):
    t = (len(x) - n) // (n // 4) + 1
    return np.abs(np.fft.rfft(x[np.arange(t)[:, None] * (n // 4) + np.arange(n)] * win)) ** 2


def smooth(e, k=5):
    return np.stack([np.convolve(c, np.ones(k) / k, 'same') for c in e.T], 1)


def inputs(dec):
    """decoded voice (8 kHz, +-1) -> (network inputs, energy of 1-3.4 kHz), one row per 8 ms"""
    p = power(dec, N, W8)
    low, ref = p @ B_LOW.T, p @ B_REF
    level, n, lv = -10., 0, np.zeros(len(p))
    for t, v in enumerate(db(low.sum(1))):
        if v > -25 and v > level - 25:
            n = min(n + 1, 250)
            level += (v - level) / n
        lv[t] = level
    x = np.concatenate([db(low) - db(ref)[:, None], (db(ref) - lv)[:, None]], 1)
    x = np.clip(x, -60, 30) / 20
    t = np.arange(len(x))
    return np.concatenate([x[np.maximum(t - b, 0)] for b in BACK], 1), ref


def targets(orig, ref):
    """original (16 kHz, +-1) -> (loudness of the four high bands re 1-3.4 kHz of the decoded voice, voice present)"""
    p = power(orig, 2 * N, W16) / 4
    tot = db(p[:, :129] @ B_LOW.T @ np.ones(10))
    return db(smooth(p @ B_HIGH.T)) - db(smooth(ref[:, None])), tot > tot.max() - 45
