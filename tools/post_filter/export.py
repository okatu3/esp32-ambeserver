"""Trained weights (p.pkl) -> dstar_pc/post_filter.bin: float scale per column + int8, see get_matrix() in post_filter.c.
usage: python3 export.py p.pkl post_filter.bin"""
import pickle
import sys

import numpy as np


def mat(m):
    m = np.asarray(m)
    s = np.abs(m).max(0) / 127 + 1e-20
    return s.astype('<f4').tobytes() + np.round(m / s).astype(np.int8).tobytes()


def vec(v):
    return np.asarray(v).astype('<f4').tobytes()


p = pickle.load(open(sys.argv[1], 'rb'))
b = b'DPF1' + mat(p['i']) + vec(p['ib'])
for a, ab, c, cb, s in p['r']:
    b += mat(a) + vec(ab) + mat(c) + vec(cb) + vec(s)
b += mat(p['o']) + vec(p['ob'])
open(sys.argv[2], 'wb').write(b)
print(len(b), 'bytes')
