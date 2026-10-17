# SPDX-License-Identifier: GPL-2.0-or-later
"""Listens to a D-STAR reflector and plays its calls through vradio (DESIGN.md 3.6). Receive only: the tool
sends the link packets (connect, keepalive, disconnect) and never any voice.

  refl_rx.py HOST REFLECTOR MODULE MYCALL [--proto dextra|dcs] [--port N] [--mymod D] [--itap CNCA0] [--time S]

  HOST       reflector address, e.g. xlx451.example.org or 1.2.3.4
  REFLECTOR  its name, e.g. XLX451, XRF123, DCS009 (DCS puts it in its packets)
  MODULE     the module to listen to, A..Z
  MYCALL     your callsign (the reflector shows it as a linked station)
  --proto    dextra (XRF, XLX; UDP 30001, default) or dcs (DCS, XLX; UDP 30051)
  --mymod    the module letter of this station (default D, like a dongle)
  --itap     the COM port towards vradio (default CNCA0; vradio runs on the other end, CNCB0)

Towards vradio the tool behaves like RS-MS3W (recorded 2026-10-17): polls FF FF FF until 10 answers, pings
about once a second, sends a header (29 20 ...) and then one voice frame (10 22 ...) at a time, each after the
radio's ACK. Run vradio first:  build_vradio\\vradio.exe -p CNCB0 -w recordings"""
import argparse, queue, socket, struct, sys, threading, time

DSVT_HDR = b"DSVT\x10\x00\x00\x00\x20\x00\x01\x02"
DSVT_VOICE = b"DSVT\x20\x00\x00\x00\x20\x00\x01\x02"
KEEPALIVE_S = 3.0
LINK_TIMEOUT_S = 30.0          # nothing from the reflector this long: connect again
STREAM_TIMEOUT_S = 1.0         # a stream without an end frame is over after this silence
ITAP_END = bytes([0x55, 0xC8, 0x7A] + [0x55] * 9)   # last-frame payload as RS-MS3W sends it


def log(msg):
    print(time.strftime("%H:%M:%S ") + msg, flush=True)


def field(s, n):
    return s.upper().ljust(n)[:n].encode()


# ------------------------------------------------------------------ ITAP towards vradio (the PC side)
class ItapPc:
    def __init__(self, port):
        import serial
        name = port if port.upper().startswith("COM") else "\\\\.\\" + port
        self.p = serial.Serial(name, 38400, timeout=0.02)
        self.q = queue.Queue()
        self.ff_run, self.after_frame = 0, False
        self.counter = 0
        self.ok = True
        threading.Thread(target=self._reader, daemon=True).start()

    def _reader(self):
        buf = b""
        while True:
            d = self.p.read(max(1, self.p.in_waiting))
            if not d:
                continue
            buf += d
            while buf:
                b = buf[0]
                if b == 0xFF:
                    if self.after_frame:
                        self.after_frame = False
                    else:
                        self.ff_run += 1
                        if self.ff_run == 3:
                            self.ff_run = 0
                            self.q.put(b"ECHO")
                    buf = buf[1:]
                    continue
                self.ff_run = 0
                if b not in (3, 4, 0x10, 0x2C):
                    buf = buf[1:]
                    continue
                if len(buf) < b:
                    break
                self.q.put(buf[:b])
                buf = buf[b:]
                self.after_frame = True

    def _get(self, timeout):
        try:
            return self.q.get(timeout=timeout)
        except queue.Empty:
            return None

    def _send(self, frame):
        self.p.write(frame + b"\xff")

    def start(self):
        """Polls until the radio has answered 10 polls (like RS-MS3W), then one ping."""
        echoes = 0
        for _ in range(300):
            self._send(b"\xff\xff")
            f = self._get(0.11)
            if f == b"ECHO":
                echoes += 1
                if echoes == 10:
                    break
        if echoes < 10:
            raise SystemExit("vradio does not answer on the ITAP port (is vradio.exe running on the other end?)")
        self.ping()
        log("vradio answers: link up")

    def ping(self):
        self._send(b"\x02\x02")
        self._wait(lambda f: f[:2] == b"\x03\x03", 0.2, "pong")

    def _wait(self, pred, timeout, what):
        end = time.time() + timeout
        while time.time() < end:
            f = self._get(end - time.time())
            if f is not None and f != b"ECHO" and pred(f):
                return True
        log(f"[W] vradio did not answer ({what})")
        return False

    def header(self, h39):
        self.counter = 0
        self._send(b"\x29\x20" + h39)
        self._wait(lambda f: f[:2] == b"\x03\x21", 0.1, "header ACK")

    def voice(self, seq, frame12, end=False):
        c = self.counter & 0xFF
        self.counter += 1
        self._send(bytes([0x10, 0x22, c, (seq % 21) | (0x40 if end else 0)]) + (ITAP_END if end else frame12))
        self._wait(lambda f: f[:2] == b"\x04\x23" and f[2] == c, 0.1, "voice ACK")


# ------------------------------------------------------------------ reflector protocols
class DExtra:
    PORT = 30001

    def __init__(self, a):
        self.a = a
        self.me = field(a.mycall, 8)

    def connect(self):
        return self.me + a_bytes(self.a.mymod) + a_bytes(self.a.module) + b"\x00"

    def disconnect(self):
        return self.me + a_bytes(self.a.mymod) + b" \x00"

    def keepalive(self):
        return self.me + b"\x00"

    def is_ack(self, p):
        return len(p) == 14 and p[10:13] == b"ACK"

    def is_nak(self, p):
        return len(p) == 14 and p[10:13] == b"NAK"

    def parse(self, p):
        """-> ("hdr", sid, h39) / ("voice", sid, seq, frame12) / None"""
        if len(p) == 56 and p[:4] == b"DSVT" and p[4] == 0x10:
            return ("hdr", p[12:14], p[15:54])
        if len(p) == 27 and p[:4] == b"DSVT" and p[4] == 0x20:
            return ("voice", p[12:14], p[14], p[15:27])
        return None


class Dcs:
    PORT = 30051

    def __init__(self, a):
        self.a = a
        self.me7 = field(a.mycall, 7)
        self.refl = field(a.reflector, 7)

    def connect(self):
        p = self.me7 + a_bytes(self.a.mymod) + a_bytes(self.a.mymod) + a_bytes(self.a.module) + b"\x00"
        p += self.refl + a_bytes(self.a.module)
        p += b"<table border=\"0\" width=\"95%\"><tr><td>vradio refl_rx (receive only)</td></tr></table>"
        return p.ljust(519, b"\x00")

    def disconnect(self):
        return self.me7 + a_bytes(self.a.mymod) + a_bytes(self.a.mymod) + b" \x00"

    def keepalive(self):
        return self.me7 + a_bytes(self.a.mymod) + b"\x00" + self.refl + a_bytes(self.a.module)

    def is_ack(self, p):
        return len(p) == 14 and p[10:13] == b"ACK"

    def is_nak(self, p):
        return len(p) == 14 and p[10:13] == b"NAK"

    def parse(self, p):
        # every DCS voice packet repeats the header (39 bytes, no CRC) before the frame
        if len(p) >= 100 and p[:4] == b"0001":
            return ("dcs", p[43:45], p[4:43], p[45], p[46:58])
        return None


def a_bytes(ch):
    return ch.upper()[:1].encode()


# ------------------------------------------------------------------ main loop
def main():
    ap = argparse.ArgumentParser(description="Listen to a D-STAR reflector through vradio (receive only)")
    ap.add_argument("host"); ap.add_argument("reflector"); ap.add_argument("module"); ap.add_argument("mycall")
    ap.add_argument("--proto", choices=["dextra", "dcs"], default="dextra")
    ap.add_argument("--port", type=int)
    ap.add_argument("--mymod", default="D")
    ap.add_argument("--itap", default="CNCA0")
    ap.add_argument("--time", type=float, default=0, help="stop (and unlink) after this many seconds; 0 = Ctrl+C")
    a = ap.parse_args()
    proto = DExtra(a) if a.proto == "dextra" else Dcs(a)
    addr = (socket.gethostbyname(a.host), a.port or proto.PORT)

    itap = ItapPc(a.itap)
    itap.start()

    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    u.settimeout(0.02)
    linked = False
    last_rx = last_ka = last_ping = last_try = 0.0
    sid = None
    last_voice = 0.0
    frames = 0
    seq = 0
    log(f"{a.proto} {a.reflector} module {a.module.upper()} at {addr[0]}:{addr[1]} as {a.mycall.upper()} {a.mymod.upper()}")
    t_end = time.time() + a.time if a.time > 0 else None
    try:
        while t_end is None or time.time() < t_end:
            now = time.time()
            if not linked and now - last_try > 5:
                u.sendto(proto.connect(), addr)
                last_try = now
                log("connecting ...")
            if linked and now - last_ka > KEEPALIVE_S:
                u.sendto(proto.keepalive(), addr)
                last_ka = now
            if linked and now - last_rx > LINK_TIMEOUT_S:
                log("[W] nothing from the reflector for 30 s: connecting again")
                linked = False
            if sid is not None and now - last_voice > STREAM_TIMEOUT_S:
                itap.voice(seq + 1, b"", end=True)
                log(f"    end (no end frame): {frames} frames")
                sid = None
            if sid is None and now - last_ping > 1.0:
                itap.ping()
                last_ping = now
            try:
                p, src = u.recvfrom(2048)
            except socket.timeout:
                continue
            except ConnectionResetError:          # ICMP port unreachable (reflector not listening)
                continue
            if src[0] != addr[0]:
                continue
            last_rx = time.time()
            if not linked:
                if proto.is_ack(p):
                    linked = True
                    last_ka = 0
                    log("linked")
                elif proto.is_nak(p):
                    raise SystemExit("the reflector refused the link (NAK): callsign not allowed or module wrong")
                continue
            r = proto.parse(p)
            if r is None:
                continue                          # keepalives and others
            if r[0] == "dcs":                     # header + frame in one packet
                _, s, h39, sq, f12 = r
                if s != sid:
                    r_hdr = ("hdr", s, h39)
                    handle_header(itap, r_hdr)
                    sid, frames = s, 0
                r = ("voice", s, sq, f12)
            if r[0] == "hdr":
                if r[1] != sid:
                    handle_header(itap, r)
                    sid, frames = r[1], 0
                last_voice = time.time()
                continue
            _, s, sq, f12 = r
            if s != sid:
                continue                          # voice of a stream whose header we missed
            last_voice = time.time()
            seq = sq & 0x1F
            if sq & 0x40:
                itap.voice(seq, f12, end=True)
                log(f"    end: {frames} frames ({frames * 0.02:.1f} s)")
                sid = None
                continue
            itap.voice(seq, f12)
            frames += 1
    except KeyboardInterrupt:
        pass
    finally:
        u.sendto(proto.disconnect(), addr)
        log("disconnected")


def handle_header(itap, r):
    h39 = r[2]
    my, sfx = h39[27:35].decode("latin-1").rstrip(), h39[35:39].decode("latin-1").rstrip()
    ur, r1, r2 = h39[19:27].decode("latin-1").rstrip(), h39[11:19].decode("latin-1"), h39[3:11].decode("latin-1")
    log(f"RX  {my}{'/' + sfx if sfx else ''}  UR={ur}  RPT1={r1}  RPT2={r2}")
    itap.header(h39)


if __name__ == "__main__":
    main()
