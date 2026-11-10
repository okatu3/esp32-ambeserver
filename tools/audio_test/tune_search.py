# SPDX-License-Identifier: GPL-2.0-or-later
"""Runs microphone recordings through the real encoder chain (pc_server over UDP, faster than real time) for a list of
tunings and scores each against speech encoded by a real AMBE chip (chip_compare.py): level, dynamics, tone.

  tune_search.py CHIP_GLOB MIC_GLOB CONFIG_FILE [PORT] [MAX_FILES]

CONFIG_FILE: one tuning per line, "name  id=value,id=value" (F2 ids of docs/PROTOCOL.md); ids a line leaves out go back
to the value in the line named "base". pc_server (build_pc/ambe_pc_server.exe -p PORT) must be running. Prints best first."""
import glob, os, socket, statistics, struct, sys, tempfile, wave

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import chip_compare as cc

chip_glob, mic_glob, cfg_file = sys.argv[1:4]
port = int(sys.argv[4]) if len(sys.argv) > 4 else 2470
max_files = int(sys.argv[5]) if len(sys.argv) > 5 else 8
u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
u.settimeout(1.0)
addr = ('127.0.0.1', port)


def xfer(pkt, want):
    u.sendto(pkt, addr)
    while True:
        r = u.recv(4096)
        if r[0] == 0x61 and r[3] == want:
            return r


RESET = bytes.fromhex('6100010033')
RATEP = bytes.fromhex('61000d000a013007634000000000000048')


def f2(i, v):
    xfer(b'\x61\x00\x04\x00\xF2' + bytes([i]) + struct.pack('>h', v), 0x00)


def run(path, out):
    w = wave.open(path)
    pcm = w.readframes(w.getnframes())
    n = len(pcm) // 320
    xfer(RESET, 0); xfer(RATEP, 0)
    ambe = [xfer(b'\x61\x01\x42\x02\x00\xa0' + struct.pack('>160h', *struct.unpack('<160h', pcm[k * 320:(k + 1) * 320])), 1)[6:15]
            for k in range(n)]
    xfer(RESET, 0); xfer(RATEP, 0)
    dec = []
    for a in ambe:
        dec += struct.unpack('>160h', xfer(b'\x61\x00\x0b\x01\x01\x48' + a, 2)[6:326])
    o = wave.open(out, 'wb')
    o.setnchannels(1); o.setsampwidth(2); o.setframerate(8000)
    o.writeframes(struct.pack('<%dh' % len(dec), *dec))
    o.close()


def parse(s):
    return {int(a): int(b) for a, b in (p.split('=') for p in s.split(',') if p)}


cfg = []
for line in open(cfg_file, encoding='utf-8'):
    p = line.split()
    if p and not line.startswith('#'):
        cfg.append((p[0], parse(p[1]) if len(p) > 1 else {}))
base = dict(cfg)['base']
all_ids = set(base)
for _, c in cfg:
    all_ids |= set(c)

chip = cc.group(chip_glob)
ct = cc.tone(chip)
cl, cs = cc.mean(chip, 'level'), cc.mean(chip, 'stdev')
mics = sorted(f for f in glob.glob(mic_glob) if 90000 < os.path.getsize(f) < 330000)
mics = mics[:: max(1, len(mics) // max_files)][:max_files]
print('chip n=%d level %.1f stdev %.1f tone %s;  %d microphone files' % (len(chip), cl, cs, ' '.join('%.0f' % v for v in ct), len(mics)), flush=True)
tmp = tempfile.mkdtemp()
res = []
for name, c in cfg:
    t = dict(base)
    t.update(c)
    for i in sorted(all_ids):
        f2(i, t.get(i, 0))
    g = []
    for k, m in enumerate(mics):
        out = os.path.join(tmp, '%d.wav' % k)
        run(m, out)
        r = cc.analyse(out)
        if r:
            g.append(r)
    tn = cc.tone(g)
    dt = [a - b for a, b in zip(tn, ct)]
    lv, sd = cc.mean(g, 'level') - cl, cc.mean(g, 'stdev') - cs
    score = abs(lv) * 0.5 + abs(sd) + statistics.mean(abs(v) for v in dt)
    res.append((score, name, lv, sd, dt, cc.mean(g, 'spread')))
    print('.', end='', flush=True)
print()
print('%6s %-16s %6s %6s %6s  tone minus chip: %s' % ('score', 'name', 'level', 'stdev', 'block', ' '.join('%4d' % b[0] for b in cc.BANDS)))
for s, n, l, d, dt, b in sorted(res):
    print('%6.2f %-16s %+6.1f %+6.1f %6.1f  %16s %s' % (s, n, l, d, b, '', ' '.join('%+4.0f' % v for v in dt)))
