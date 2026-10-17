# SPDX-License-Identifier: GPL-2.0-or-later
"""A stand-in reflector for testing vradio/refl_rx.py without the internet: accepts one DExtra or DCS link,
answers keepalives, then streams the AMBE frames of a file (from make_ambe.py) in real time as one call, with
the formats of xlxd (DExtra: DSVT 56/27-byte packets; DCS: 100-byte "0001" packets).

  fake_reflector.py --proto dextra|dcs --ambe FILE [--port N] [--msg TEXT] [--pace MS] [--jitter MS]"""
import argparse, random, socket, struct, time

SYNC = bytes([0x55, 0x2D, 0x16])
SCR = bytes([0x70, 0x4F, 0x93])


def crc_dstar(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    return (~crc) & 0xFFFF


def field(s, n):
    return s.upper().ljust(n)[:n].encode()


def frames12(ambe, msg):
    msg = msg.ljust(20)[:20].encode()
    out = []
    for i, a in enumerate(ambe):
        pos = i % 21
        if pos == 0:
            sd = SYNC
        else:
            raw = b"\x66\x66\x66"
            if pos <= 8:
                part = (pos - 1) // 2
                c = msg[part * 5:part * 5 + 5]
                raw = bytes([0x40 | part]) + c[:2] if pos & 1 else c[2:5]
            sd = bytes(x ^ y for x, y in zip(raw, SCR))
        out.append(a + sd)
    return out


def decode_message(frames):
    msg = [" "] * 20
    for i in range(1, len(frames) - 1):
        pos = i % 21
        if pos and pos & 1:
            x = bytes(p ^ q for p, q in zip(frames[i][9:], SCR))
            y = bytes(p ^ q for p, q in zip(frames[i + 1][9:], SCR))
            if x[0] & 0xF0 == 0x40 and x[0] & 0x0F < 4:
                k = x[0] & 0x0F
                msg[k * 5:k * 5 + 5] = (x[1:] + y).decode("latin-1")
    return "".join(msg).rstrip()


class Receiver:
    """Checks a call transmitted by the client and saves its AMBE."""
    def __init__(self, proto, out):
        self.proto, self.out = proto, out
        self.header, self.crc_ok, self.frames, self.seqs, self.end, self.sid = None, None, [], [], None, None
        self.t0 = self.t_last = None

    def packet(self, q):
        if self.proto == "dextra" and len(q) == 56 and q[:4] == b"DSVT" and q[4] == 0x10:
            if self.header is None:
                self.header, self.sid = q[15:54], q[12:14]
                self.crc_ok = crc_dstar(q[15:54]) == q[54] | (q[55] << 8)
                print(f"client header: {self.describe()}  crc {'ok' if self.crc_ok else 'BAD'}", flush=True)
            return
        if self.proto == "dextra" and len(q) == 27 and q[:4] == b"DSVT" and q[4] == 0x20:
            self.voice(q[12:14], q[14], q[15:27])
        elif self.proto == "dcs" and len(q) >= 100 and q[:4] == b"0001":
            if self.header is None:
                self.header, self.sid, self.crc_ok = q[4:43], q[43:45], True
                print(f"client header (DCS): {self.describe()}  text {q[64:84]!r}", flush=True)
            self.voice(q[43:45], q[45], q[46:58])

    def describe(self):
        h = self.header
        s = lambda b: b.decode("latin-1")
        return f"MY {s(h[27:35])}/{s(h[35:39])} UR {s(h[19:27])} RPT1 {s(h[11:19])} RPT2 {s(h[3:11])} flags {h[:3].hex()}"

    def voice(self, sid, seq, f12):
        now = time.perf_counter()
        if self.t0 is None:
            self.t0 = now
        self.t_last = now
        if seq & 0x40:
            self.end = f12
            n = len(self.frames)
            ok_seq = self.seqs == [i % 21 for i in range(n)] and (seq & 0x1F) == n % 21
            sync = all(self.frames[i][9:] == SYNC for i in range(0, n, 21))
            pace = (self.t_last - self.t0) * 1000 / max(1, n)
            print(f"client call: {n} frames, {pace:.2f} ms per frame, positions {'ok' if ok_seq else 'BAD'}, "
                  f"sync {'ok' if sync else 'BAD'}, message \"{decode_message(self.frames)}\", end {f12.hex(' ')}", flush=True)
            if self.out:
                open(self.out, "wb").write(b"".join(f[:9] for f in self.frames))
            return
        self.frames.append(f12)
        self.seqs.append(seq)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--proto", choices=["dextra", "dcs"], required=True)
    ap.add_argument("--ambe", help="stream these frames to the client as one call (omit: no call)")
    ap.add_argument("--rx-out", help="save the AMBE of the call the client transmits (9 bytes per frame)")
    ap.add_argument("--wait", type=float, default=0, help="seconds to run after linking (default: until the stream is sent + 15 s)")
    ap.add_argument("--port", type=int)
    ap.add_argument("--msg", default="FAKE REFLECTOR TEST")
    ap.add_argument("--pace", type=float, default=20.0, help="ms per frame (a real Peanut call via XRF080 came at 22.4)")
    ap.add_argument("--jitter", type=float, default=0.0, help="random extra delay per frame, 0..N ms (frames then come in bursts)")
    a = ap.parse_args()
    port = a.port or (30001 if a.proto == "dextra" else 30051)
    d = open(a.ambe, "rb").read() if a.ambe else b""
    ambe = [d[i:i + 9] for i in range(0, len(d) - 8, 9)]
    fr = frames12(ambe, a.msg)
    h39 = b"\x00\x00\x00" + field("XLX999 B", 8) + field("XLX999 G", 8) + field("CQCQCQ", 8) + field("JA9TST", 8) + field("FAKE", 4)

    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    u.bind(("127.0.0.1", port))
    u.settimeout(30)
    p, peer = u.recvfrom(2048)
    ok = (len(p) == 11 and p[9:10] != b" ") if a.proto == "dextra" else len(p) == 519
    print(f"connect from {peer}: {len(p)} bytes, callsign {p[:8]!r}, module {p[8:9]!r} -> {p[9:10]!r}: {'ok' if ok else 'BAD'}", flush=True)
    if not ok:
        return
    u.sendto(p[:10] + b"ACK\x00", peer)
    keepalives = 0
    u.settimeout(0.001)
    t_start = time.perf_counter() + 1.0
    sid = struct.pack("<H", 0x1234)
    i = -1                                       # -1: header still to send
    t = t_start
    disconnected = False
    rx = Receiver(a.proto, a.rx_out)
    while not disconnected:
        try:
            q, _ = u.recvfrom(2048)
            if len(q) == 11 and q[9:10] == b" ":
                disconnected = True
                print("disconnect received", flush=True)
            elif len(q) in (9, 17):
                keepalives += 1
            else:
                rx.packet(q)
        except (socket.timeout, BlockingIOError, ConnectionResetError):
            pass
        now = time.perf_counter()
        if i <= len(fr) and now >= t:
            if a.proto == "dextra":
                if i < 0:
                    c = crc_dstar(h39)
                    u.sendto(b"DSVT\x10\x00\x00\x00\x20\x00\x01\x02" + sid + b"\x80" + h39 + struct.pack("<H", c), peer)
                elif i < len(fr):
                    u.sendto(b"DSVT\x20\x00\x00\x00\x20\x00\x01\x02" + sid + bytes([i % 21]) + fr[i], peer)
                else:
                    u.sendto(b"DSVT\x20\x00\x00\x00\x20\x00\x01\x02" + sid + bytes([(i % 21) | 0x40]) +
                             bytes([0x55, 0xC8, 0x7A, 0, 0, 0, 0, 0, 0, 0x25, 0x1A, 0xC6]), peer)
            else:
                if i >= 0:
                    last = i == len(fr)
                    f12 = fr[i] if not last else bytes([0x55, 0xC8, 0x7A, 0, 0, 0, 0, 0, 0, 0x25, 0x1A, 0xC6])
                    pkt = b"0001" + h39 + sid + bytes([(i % 21) | (0x40 if last else 0)]) + f12
                    pkt += struct.pack("<I", i)[:3] + b"\x01" + b"\x00" * 38
                    u.sendto(pkt, peer)
            i += 1
            if i > 0:
                nominal = t_start + (i - 1) * a.pace / 1000.0
                t = max(t, nominal + random.uniform(0, a.jitter) / 1000.0)   # never earlier than the previous frame
            if i == len(fr) + 1:
                print(f"stream sent: {len(fr)} frames", flush=True)
        if now - t_start > (a.wait if a.wait else len(fr) * 0.02 + 15):
            break
    print(f"keepalives received: {keepalives}", flush=True)


if __name__ == "__main__":
    main()
