# SPDX-License-Identifier: GPL-2.0-or-later
"""Plays RS-MS3W towards a virtual radio (dstar_pc / dstar_cli --rsms3w, or vradio) on a COM port and checks the
radio's transmission: polls until 10 answers, pings every ~1.1 s (not while the radio sends), receives the radio's
header and voice like RS-MS3W 1.1.5 did with the ID-31 (no ACKs back), and saves the AMBE.

  rsms3w_sim.py PORT [--seconds S] [--ambe-out FILE] [--call AMBEFILE]
  PORT        CNCA0 / COM20 ... (the radio is on the other end of the com0com pair)
  --call FILE also deliver one call to the radio first (AMBE from make_ambe.py), as RS-MS3W relays the network"""
import argparse, queue, sys, threading, time

SYNC = bytes([0x55, 0x2D, 0x16])
SCR = bytes([0x70, 0x4F, 0x93])


def crc_dstar(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    return (~crc) & 0xFFFF


def message(frames):
    msg = [" "] * 20
    for i in range(1, len(frames) - 1):
        if i % 21 and (i % 21) & 1:
            x = bytes(p ^ q for p, q in zip(frames[i][9:], SCR))
            y = bytes(p ^ q for p, q in zip(frames[i + 1][9:], SCR))
            if x[0] & 0xF0 == 0x40 and x[0] & 0x0F < 4:
                k = x[0] & 0x0F
                msg[k * 5:k * 5 + 5] = (x[1:] + y).decode("latin-1")
    return "".join(msg).rstrip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("--seconds", type=float, default=30)
    ap.add_argument("--ambe-out")
    ap.add_argument("--call")
    a = ap.parse_args()
    import serial
    name = a.port if a.port.upper().startswith("COM") else "\\\\.\\" + a.port
    p = serial.Serial(name, 38400, timeout=0.01)
    q = queue.Queue()

    def reader():
        buf, ff, after = b"", 0, False
        while True:
            d = p.read(max(1, p.in_waiting))
            if not d:
                continue
            buf += d
            while buf:
                b = buf[0]
                if b == 0xFF:
                    if after:
                        after = False
                    else:
                        ff += 1
                        if ff == 3:
                            ff = 0
                            q.put((time.perf_counter(), b"ECHO"))
                    buf = buf[1:]
                    continue
                ff = 0
                if b not in (3, 4, 0x10, 0x2C):
                    buf = buf[1:]
                    continue
                if len(buf) < b:
                    break
                q.put((time.perf_counter(), buf[:b]))
                buf, after = buf[b:], True
    threading.Thread(target=reader, daemon=True).start()
    send = lambda f: p.write(f + b"\xff")

    echoes = 0
    while echoes < 10:                               # RS-MS3W: polls until 10 answers
        send(b"\xff\xff")
        try:
            _, f = q.get(timeout=0.11)
            echoes += f == b"ECHO"
        except queue.Empty:
            pass
    print(f"radio answered 10 polls", flush=True)

    if a.call:                                       # deliver one call, waiting for each ACK like RS-MS3W
        d = open(a.call, "rb").read()
        ambe = [d[i:i + 9] for i in range(0, len(d) - 8, 9)]
        h = b"\x02\x00\x00" + b"JG4VMJ P" + b"JG4VMJ G" + b"JG4VMJ  " + b"JA4TST  " + b"SIM "
        send(b"\x29\x20" + h)
        for i, am in enumerate(ambe):
            sd = SYNC if i % 21 == 0 else bytes(x ^ y for x, y in zip(b"\x66\x66\x66", SCR))
            send(bytes([0x10, 0x22, i & 0xFF, i % 21]) + am + sd)
            t0 = time.perf_counter()
            while time.perf_counter() - t0 < 0.1:
                try:
                    _, f = q.get(timeout=0.1)
                    if f[:2] == b"\x04\x23":
                        break
                except queue.Empty:
                    pass
        send(bytes([0x10, 0x22, len(ambe) & 0xFF, (len(ambe) % 21) | 0x40]) + bytes([0x55, 0xC8, 0x7A] + [0x55] * 9))
        print(f"delivered a call of {len(ambe)} frames", flush=True)

    t_end = time.perf_counter() + a.seconds
    last_ping = 0
    hdr, frames, times, counters, seqs, end = None, [], [], [], [], None
    while time.perf_counter() < t_end:
        now = time.perf_counter()
        if hdr is None and now - last_ping > 1.1:     # no pings while the radio transmits
            send(b"\x02\x02")
            last_ping = now
        try:
            t, f = q.get(timeout=0.02)
        except queue.Empty:
            continue
        if f[:2] == b"\x2c\x10":
            hdr = f
            h = f[2:41]
            s = lambda b: b.decode("latin-1")
            print(f"radio header: MY {s(h[27:35])}/{s(h[35:39])} UR {s(h[19:27])} RPT1 {s(h[11:19])} RPT2 {s(h[3:11])} "
                  f"crc {'ok' if crc_dstar(h) == f[41] | (f[42] << 8) else 'BAD'} last {f[43]:02x}", flush=True)
        elif f[:2] == b"\x10\x12" and hdr is not None:
            if f[3] & 0x40:
                end = f
                n = len(frames)
                gaps = [(b - a_) * 1000 for a_, b in zip(times, times[1:])]
                print(f"radio call: {n} frames, {(times[-1] - times[0]) * 1000 / max(1, n - 1):.2f} ms per frame "
                      f"(gaps {min(gaps):.1f}..{max(gaps):.1f}), counters {'ok' if counters == [i & 0xFF for i in range(n)] else 'BAD'}, "
                      f"positions {'ok' if seqs == [i % 21 for i in range(n)] else 'BAD'}, "
                      f"sync {'ok' if all(frames[i][9:] == SYNC for i in range(0, n, 21)) else 'BAD'}, "
                      f"message \"{message(frames)}\", end {f[4:16].hex(' ')}", flush=True)
                if a.ambe_out:
                    open(a.ambe_out, "wb").write(b"".join(x[:9] for x in frames))
                hdr = None
                frames, times, counters, seqs = [], [], [], []
            else:
                frames.append(f[4:16]); times.append(t); counters.append(f[2]); seqs.append(f[3])
        elif f[:2] == b"\x03\x03" and f[2] != 0:
            print(f"radio status pong {f.hex(' ')}", flush=True)


if __name__ == "__main__":
    main()
