# SPDX-License-Identifier: GPL-2.0-or-later
"""Same words, real AMBE chip vs our encoder, compared at the level of the decoded model parameters.

  phrase_compare.py CHIP.ambe MIC.wav "id=v,id=v" [PORT] [--chunks N]

CHIP.ambe: what a radio sent (9 bytes per frame; dstar_pc's *_radio_*.ambe). MIC.wav: the same words through the PC's
microphone, encoded here by pc_server (build_pc/ambe_pc_server.exe -p PORT) with the given F2 tuning. Each side is split
into utterances at pauses; utterance k of one side is aligned to utterance k of the other by dynamic time warping, and the
position within the words is reported in N equal chunks: pitch (Hz), share of harmonics voiced, tone per band (dB, ours
minus chip, after removing the overall level difference)."""
import socket, statistics, struct, sys, wave

args = [a for a in sys.argv[1:]]
chunks = 11
if '--chunks' in args:
    i = args.index('--chunks')
    chunks = int(args[i + 1])
    del args[i:i + 2]
chip_file, mic_file, tune = args[:3]
port = int(args[3]) if len(args) > 3 else 2470
u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
u.settimeout(1.0)
addr = ('127.0.0.1', port)
BANDS = [(100, 300), (300, 600), (600, 1000), (1000, 1500), (1500, 2000), (2000, 2500), (2500, 3000), (3000, 3800)]
RESET = bytes.fromhex('6100010033')
RATEP = bytes.fromhex('61000d000a013007634000000000000048')


def xfer(pkt, want):
    u.sendto(pkt, addr)
    while True:
        r = u.recv(4096)
        if r[0] == 0x61 and r[3] == want:
            return r


def f2(i, v):
    xfer(b'\x61\x00\x04\x00\xF2' + bytes([i]) + struct.pack('>h', v), 0x00)


def decode(ambe):
    """one dict per frame: f0, voiced share, band levels"""
    xfer(RESET, 0); xfer(RATEP, 0)
    out = []
    for a in ambe:
        u.sendto(b'\x61\x00\x0b\x01\x01\x48' + a, addr)
        info = None
        for _ in range(4):
            r = u.recv(4096)
            if r[3] == 0 and r[4] == 0xF3:
                info = r
            if info is not None and got_audio(r):
                break
            if got_audio(r) and info is not None:
                break
            if info is not None:
                break
        out.append(frame(info))
    return out


def got_audio(r):
    return r[3] == 2


def frame(r):
    w0 = struct.unpack('>H', r[5:7])[0] / 10000.0
    gamma = struct.unpack('>h', r[7:9])[0] / 100.0
    L, voiced = r[9], r[10]
    ml = [struct.unpack('b', r[11 + i:12 + i])[0] / 8.0 for i in range(L)]
    f0 = w0 * 8000 / 6.283185
    b = []
    for lo, hi in BANDS:
        v = [ml[i] for i in range(L) if lo <= (i + 1) * f0 < hi]
        b.append(statistics.mean(v) * 6.02 if v else None)
    return dict(f0=f0, gamma=gamma, L=L, voiced=voiced / max(1, L), bands=b)


def encode(pcm, n):
    xfer(RESET, 0); xfer(RATEP, 0)
    return [xfer(b'\x61\x01\x42\x02\x00\xa0' + struct.pack('>160h', *struct.unpack('<160h', pcm[k * 320:(k + 1) * 320])), 1)[6:15]
            for k in range(n)]


def utterances(fr):
    """stretches of speech split at pauses (>= 150 ms under the threshold)"""
    g = [f['gamma'] for f in fr]
    th = statistics.median(sorted(g)[-max(10, len(g) // 3):]) - 4.0
    out, cur, gap = [], [], 0
    for i, v in enumerate(g):
        if v > th:
            if gap and gap < 8 and cur:
                cur += list(range(i - gap, i))
            elif gap >= 8 and cur:
                out.append(cur); cur = []
            cur.append(i)
            gap = 0
        elif cur:
            gap += 1
    if cur:
        out.append(cur)
    return [c for c in out if len(c) >= 20]


def feat(f):
    v = [x if x is not None else 0.0 for x in f['bands']]
    m = statistics.mean(v)
    return [x - m for x in v]


def dtw(a, b):
    """aligned frame pairs (index into a, index into b)"""
    A, B = [feat(f) for f in a], [feat(f) for f in b]
    n, m = len(a), len(b)
    INF = 1e18
    c = [[INF] * (m + 1) for _ in range(n + 1)]
    c[0][0] = 0
    for i in range(1, n + 1):
        for j in range(max(1, i - 40), min(m, i + 40) + 1):
            d = sum((p - q) ** 2 for p, q in zip(A[i - 1], B[j - 1]))
            c[i][j] = d + min(c[i - 1][j], c[i][j - 1], c[i - 1][j - 1])
    i, j, path = n, m, []
    while i > 0 and j > 0:
        path.append((i - 1, j - 1))
        s = min((c[i - 1][j - 1], 0), (c[i - 1][j], 1), (c[i][j - 1], 2))[1]
        i, j = (i - 1, j - 1) if s == 0 else ((i - 1, j) if s == 1 else (i, j - 1))
    return path[::-1]


d = open(chip_file, 'rb').read()
chip_ambe = [d[i:i + 9] for i in range(0, len(d) - 8, 9)]
w = wave.open(mic_file)
pcm = w.readframes(w.getnframes())
mic_n = len(pcm) // 320
f2(12, 1)
tuned = {int(a): int(b) for a, b in (p.split('=') for p in tune.split(',') if p)}
for i, v in tuned.items():
    f2(i, v)
ours_ambe = encode(pcm, mic_n)
chip = decode(chip_ambe)
ours = decode(ours_ambe)
f2(12, 0)
uc, uo = utterances(chip), utterances(ours)
print('chip %d frames, utterances %s;  ours %d frames, utterances %s' % (len(chip), [len(x) for x in uc], len(ours), [len(x) for x in uo]))
n = min(len(uc), len(uo))
if not n:
    raise SystemExit('no utterances found')
rows = [[] for _ in range(chunks)]
for k in range(n):
    ca, oa = [chip[i] for i in uc[k]], [ours[i] for i in uo[k]]
    path = dtw(ca, oa)
    for pos, (i, j) in enumerate(path):
        rows[min(chunks - 1, pos * chunks // len(path))].append((ca[i], oa[j]))
all_pairs = [p for r in rows for p in r]


def avg(v):
    return statistics.mean(v) if v else 0.0


lev = avg([avg([x for x in o['bands'] if x is not None]) - avg([x for x in c['bands'] if x is not None]) for c, o in all_pairs])
print('overall level of the harmonics, ours minus chip: %+.1f dB (removed below)' % lev)
print('%-5s %14s %13s  tone ours-chip: %s' % ('pos', 'f0 chip/ours', 'voiced c/o', ' '.join('%5d' % b[0] for b in BANDS)))
for r, chunk in zip(rows, range(chunks)):
    if not r:
        continue
    tone = []
    for b in range(len(BANDS)):
        v = [o['bands'][b] - c['bands'][b] - lev for c, o in r if o['bands'][b] is not None and c['bands'][b] is not None]
        tone.append('%+5.0f' % avg(v) if v else '    .')
    print('%2d/%-2d %6.0f /%5.0f %6.2f /%5.2f  %14s %s' % (chunk + 1, chunks, statistics.median([c['f0'] for c, _ in r]), statistics.median([o['f0'] for _, o in r]),
                                                          avg([c['voiced'] for c, _ in r]), avg([o['voiced'] for _, o in r]), '', ' '.join(tone)))
octave = sum(1 for c, o in all_pairs if c['voiced'] > 0.2 and o['voiced'] > 0.2 and (o['f0'] / c['f0'] > 1.5 or o['f0'] / c['f0'] < 0.67))
print('frames with pitch off by an octave or so: %d of %d;  voiced share chip %.2f, ours %.2f' % (octave, len(all_pairs), avg([c['voiced'] for c, _ in all_pairs]), avg([o['voiced'] for _, o in all_pairs])))
