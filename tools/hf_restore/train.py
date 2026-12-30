"""Trains the network of dstar_pc/hf_restore.c and writes dstar_pc/hf_restore_net.h.
usage: python3 train.py ORIG DECODED [DECODED ...] > ../../dstar_pc/hf_restore_net.h     (numpy, soundfile, scikit-learn)
ORIG: folder of 16 kHz recordings with real sound up to 7.6 kHz. DECODED: folders with the same file names, 8 kHz,
encoded and decoded (tools/post_filter/ambe_roundtrip.c), time-aligned with ORIG; one per decoder, or with the post-filter."""
import glob
import os
import sys
from concurrent.futures import ProcessPoolExecutor

import numpy as np
import soundfile as sf
from sklearn.neural_network import MLPRegressor

from features import inputs, targets


def pair(a):
    r, d = sf.read(a[0])[0], sf.read(a[1])[0]
    n = min(len(r) // 2, len(d))
    x, ref = inputs(d[:n])
    y, on = targets(r[:2 * n], ref)
    return x[on][::3], np.clip(y[on][::3], -40, 25) / 10


def table(name, a):
    a = np.atleast_1d(a)
    f = lambda v: ', '.join(f'{u:.4f}f' for u in v)
    if a.ndim == 1:
        return f'static const float {name}[{len(a)}] = {{ {f(a)} }};\n'
    return f'static const float {name}[{a.shape[0]}][{a.shape[1]}] = {{\n' + ''.join(f'    {{ {f(r)} }},\n' for r in a) + '};\n'


if __name__ == '__main__':
    files = [(o, os.path.join(d, os.path.basename(o))) for o in sorted(glob.glob(sys.argv[1] + '/*.wav')) for d in sys.argv[2:]]
    with ProcessPoolExecutor() as ex:
        r = list(ex.map(pair, files, chunksize=8))
    x, y = np.concatenate([a for a, _ in r]), np.concatenate([b for _, b in r])
    m = MLPRegressor(hidden_layer_sizes=(48, 24), activation='tanh', batch_size=512, learning_rate_init=3e-3, max_iter=25,
                     n_iter_no_change=25, random_state=0).fit(x, y)
    print(len(files), 'files,', len(x), 'frames, loss', m.loss_, file=sys.stderr)
    w, b = m.coefs_, m.intercepts_
    print('/* Made by tools/hf_restore/train.py; do not edit. */\n#pragma once\n'
          f'#define HR_CTX 4\n#define HR_H1 {len(b[0])}\n#define HR_H2 {len(b[1])}\n'
          + ''.join(table(f'HR_W{i + 1}', w[i].T) + table(f'HR_B{i + 1}', b[i]) for i in range(3)), end='')
