# SPDX-License-Identifier: GPL-2.0-or-later
"""A private D-STAR reflector for audio work (dstar_pc/README.md): DExtra (UDP 30001) and DCS (UDP 30051) on one
or more modules, with

  * ECHO   on the echo module (default E): every call is sent back to its sender 1 s after it ends, same AMBE
           frames, in real time - you hear yourself the way others would;
  * RELAY  on every other module: calls are passed to all other stations linked to that module (dstar_pc, BlueDV,
           dstar_pc bridging a real ID-31 ...), DExtra and DCS mixed;
  * RECORD every call: <dir>/<time>_<module>_<call>.ambe (9 bytes per frame) + .txt (header, length, timing,
           silence share) and, with --decoder udp:HOST[:PORT] (a DV3000 server: pc_server or the ESP32), a .wav
           decoded by it.

  parrot_reflector.py [--bind 127.0.0.1] [--name XLX000] [--echo E] [--dir recordings/parrot] [--decoder udp:127.0.0.1:2460]

Clients link with host 127.0.0.1 (or this PC's address with --bind 0.0.0.0), any reflector name, any module.
Nothing here talks to the internet."""
import argparse, os, random, socket, struct, threading, time, wave

SYNC = bytes([0x55, 0x2D, 0x16])
SILENCE = bytes([0x9E, 0x8D, 0x32, 0x88, 0x26, 0x1A, 0x3F, 0x61, 0xE8])
END12 = bytes([0x55, 0xC8, 0x7A, 0, 0, 0, 0, 0, 0, 0x25, 0x1A, 0xC6])
CLIENT_TIMEOUT = 30.0
STREAM_TIMEOUT = 1.0


def crc_dstar(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    return (~crc) & 0xFFFF


def log(msg):
    print(time.strftime("%H:%M:%S ") + msg, flush=True)


def s(b):
    return b.decode("latin-1")


class Client:
    def __init__(self, proto, addr, call, mymod, module):
        self.proto, self.addr, self.call, self.mymod, self.module = proto, addr, call, mymod, module
        self.last = time.time()


class Stream:
    def __init__(self, sid, header, module, src):
        self.sid, self.header, self.module, self.src = sid, header, module, src
        self.frames, self.times = [], []
        self.t0 = self.last = time.time()


class Reflector:
    def __init__(self, a):
        self.a = a
        self.name = a.name.upper().ljust(8)[:8]
        self.socks = {}
        for proto, port in (("dextra", a.dextra_port), ("dcs", a.dcs_port)):
            u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            u.bind((a.bind, port))
            u.settimeout(0.005)
            self.socks[proto] = u
        self.clients = {}          # (proto, addr) -> Client
        self.streams = {}          # (proto, addr, sid) -> Stream
        self.lock = threading.Lock()
        os.makedirs(a.dir, exist_ok=True)

    # ---------------------------------------------------------------- sending
    def send(self, c, pkt):
        self.socks[c.proto].sendto(pkt, c.addr)

    def send_stream_start(self, c, sid, header39):
        if c.proto == "dextra":
            self.send(c, b"DSVT\x10\x00\x00\x00\x20\x00\x01\x02" + sid + b"\x80" + header39 +
                      struct.pack("<H", crc_dstar(header39)))

    def send_frame(self, c, sid, header39, i, f12, end=False):
        seq = (i % 21) | (0x40 if end else 0)
        if c.proto == "dextra":
            self.send(c, b"DSVT\x20\x00\x00\x00\x20\x00\x01\x02" + sid + bytes([seq]) + (END12 if end else f12))
        else:
            pkt = b"0001" + header39 + sid + bytes([seq]) + (END12 if end else f12)
            pkt += struct.pack("<I", i)[:3] + b"\x01\x00\x21" + b" " * 20 + b"\x00" * 16
            self.send(c, pkt)

    # ---------------------------------------------------------------- receiving
    def handle(self, proto, p, addr):
        key = (proto, addr)
        c = self.clients.get(key)
        if proto == "dextra" and len(p) == 11:
            call, mymod, mod = s(p[:8]).strip(), chr(p[8]), chr(p[9])
            if mod == " ":
                self.drop(key, "unlinked")
            else:
                self.clients[key] = Client(proto, addr, call, mymod, mod)
                self.socks[proto].sendto(p[:10] + b"ACK\x00", addr)
                log(f"linked   {call} {mymod} -> module {mod} (DExtra {addr[0]}:{addr[1]})")
            return
        if proto == "dcs" and len(p) == 519:
            call, mymod, mod = s(p[:7]).strip(), chr(p[8]), chr(p[9])
            self.clients[key] = Client(proto, addr, call, mymod, mod)
            self.socks[proto].sendto(p[:7] + b" " + p[8:10] + b"ACK\x00", addr)
            log(f"linked   {call} {mymod} -> module {mod} (DCS {addr[0]}:{addr[1]})")
            return
        if proto == "dcs" and len(p) in (11, 19) and p[9:10] == b" ":
            self.drop(key, "unlinked")
            return
        if c is None:
            return
        c.last = time.time()
        if proto == "dextra" and len(p) == 9:
            self.send(c, self.name.encode() + b"\x00")                   # keepalive back
            return
        if proto == "dcs" and len(p) in (9, 15, 17, 19, 22):
            self.send(c, self.name[:7].encode() + c.module.encode() + b" " + c.call.ljust(7)[:7].encode() +
                      c.mymod.encode() * 2 + b"\x0a\x00\x20\x20")
            return
        # voice
        if proto == "dextra" and len(p) == 56 and p[:4] == b"DSVT" and p[4] == 0x10:
            self.start(c, p[12:14], p[15:54])
        elif proto == "dextra" and len(p) == 27 and p[:4] == b"DSVT" and p[4] == 0x20:
            self.frame(c, p[12:14], p[14], p[15:27])
        elif proto == "dcs" and len(p) >= 100 and p[:4] == b"0001":
            if (proto, addr, p[43:45]) not in self.streams:
                self.start(c, p[43:45], p[4:43])
            self.frame(c, p[43:45], p[45], p[46:58])

    def drop(self, key, why):
        c = self.clients.pop(key, None)
        if c:
            log(f"{why:8} {c.call} {c.mymod} (module {c.module})")

    def start(self, c, sid, header39):
        k = (c.proto, c.addr, sid)
        if k in self.streams:
            return
        st = Stream(sid, header39, c.module, c)
        self.streams[k] = st
        h = header39
        log(f"RX  {c.module}  {s(h[27:35]).strip()}/{s(h[35:39]).strip()}  UR {s(h[19:27])}  RPT1 {s(h[11:19])}  "
            f"from {c.call} {c.mymod}{'   -> echo' if c.module == self.a.echo else ''}")
        # relay: start the stream at every other client on the module
        st.out_sid = os.urandom(2)
        st.relay_to = [o for o in self.clients.values() if o is not c and o.module == c.module] \
            if c.module != self.a.echo else []
        hdr = self.relay_header(header39, c.module)
        for o in st.relay_to:
            self.send_stream_start(o, st.out_sid, hdr)

    def relay_header(self, header39, module):
        h = bytearray(header39)
        h[3:11] = (self.name[:7] + module).encode()                     # RPT2 = reflector + module
        return bytes(h)

    def frame(self, c, sid, seq, f12):
        k = (c.proto, c.addr, sid)
        st = self.streams.get(k)
        if st is None:
            return
        st.last = time.time()
        end = bool(seq & 0x40)
        hdr = self.relay_header(st.header, st.module)
        for o in st.relay_to:
            self.send_frame(o, st.out_sid, hdr, len(st.frames), f12, end)
        if end:
            del self.streams[k]
            self.finish(st)
            return
        st.frames.append(f12)
        st.times.append(st.last)

    def finish(self, st, why=""):
        h = st.header
        n = len(st.frames)
        my = s(h[27:35]).strip()
        silent = sum(f[:9] == SILENCE for f in st.frames)
        pace = (st.times[-1] - st.times[0]) * 1000 / (n - 1) if n > 1 else 0
        gaps = [(b - a) * 1000 for a, b in zip(st.times, st.times[1:])]
        log(f"    end{why}: {n} frames ({n * 0.02:.1f} s), {pace:.2f} ms/frame, longest gap {max(gaps, default=0):.0f} ms, "
            f"silence frames {silent} ({100 * silent / max(1, n):.0f} %)")
        if n == 0:
            return
        base = os.path.join(self.a.dir, time.strftime("%Y%m%d_%H%M%S") + f"_{st.module}_{my or 'unknown'}")
        open(base + ".ambe", "wb").write(b"".join(f[:9] for f in st.frames))
        with open(base + ".txt", "w", encoding="utf-8") as t:
            t.write(f"MY {s(h[27:35])}/{s(h[35:39])}\nUR {s(h[19:27])}\nRPT1 {s(h[11:19])}\nRPT2 {s(h[3:11])}\n"
                    f"flags {h[:3].hex()}\nframes {n}\nseconds {n * 0.02:.2f}\nms_per_frame {pace:.2f}\n"
                    f"longest_gap_ms {max(gaps, default=0):.0f}\nsilence_frames {silent}\nfrom {st.src.call} {st.src.mymod}\n")
        if self.a.decoder:
            threading.Thread(target=self.decode, args=(base, [f[:9] for f in st.frames]), daemon=True).start()
        if st.module == self.a.echo and st.src.addr in [c.addr for c in self.clients.values()]:
            threading.Thread(target=self.echo, args=(st,), daemon=True).start()

    def echo(self, st):
        time.sleep(1.0)
        c = st.src
        sid = os.urandom(2)
        h = bytearray(self.relay_header(st.header, st.module))
        h[35:39] = b"ECHO"                                               # suffix shows it is the echo
        h = bytes(h)
        log(f"    echo back to {c.call} {c.mymod}: {len(st.frames)} frames")
        with self.lock:
            self.send_stream_start(c, sid, h)
            self.send_stream_start(c, sid, h)
        t = time.perf_counter()
        for i, f in enumerate(st.frames + [None]):
            t += 0.02
            while time.perf_counter() < t:
                time.sleep(0.001)
            with self.lock:
                self.send_frame(c, sid, h, i, f, end=f is None)

    def decode(self, base, ambe):
        spec = self.a.decoder[4:]
        host, _, port = spec.partition(":")
        u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        u.settimeout(1.0)
        addr = (host, int(port or 2460))
        try:
            u.sendto(bytes.fromhex("6100010033"), addr); u.recv(64)          # reset: fresh decoder history
            pcm = b""
            for a in ambe:
                u.sendto(b"\x61\x00\x0b\x01\x01\x48" + a, addr)
                while True:
                    r = u.recv(4096)
                    if r[0] == 0x61 and r[3] == 0x02:
                        break
                pcm += struct.pack("<160h", *struct.unpack(">160h", r[6:326]))
            w = wave.open(base + ".wav", "wb"); w.setnchannels(1); w.setsampwidth(2); w.setframerate(8000)
            w.writeframes(pcm); w.close()
        except OSError as e:
            log(f"    [W] decoder {self.a.decoder} did not answer ({e}); only the .ambe was saved")

    # ---------------------------------------------------------------- main loop
    def run(self):
        log(f"parrot reflector {self.name.strip()} on {self.a.bind}: DExtra {self.a.dextra_port}, DCS {self.a.dcs_port}; "
            f"echo on module {self.a.echo}, relay on the others; recording to {self.a.dir}")
        while True:
            for proto, u in self.socks.items():
                try:
                    while True:
                        p, addr = u.recvfrom(2048)
                        with self.lock:
                            self.handle(proto, p, addr)
                except (socket.timeout, BlockingIOError):
                    pass
                except ConnectionResetError:
                    pass
            now = time.time()
            with self.lock:
                for k, c in list(self.clients.items()):
                    if now - c.last > CLIENT_TIMEOUT:
                        self.drop(k, "timeout")
                for k, st in list(self.streams.items()):
                    if now - st.last > STREAM_TIMEOUT:
                        del self.streams[k]
                        hdr = self.relay_header(st.header, st.module)
                        for o in st.relay_to:
                            self.send_frame(o, st.out_sid, hdr, len(st.frames), None, True)
                        self.finish(st, " (no end frame)")


def main():
    ap = argparse.ArgumentParser(description="private D-STAR reflector with echo, relay and recording")
    ap.add_argument("--bind", default="127.0.0.1", help="0.0.0.0 to let other PCs on the LAN link")
    ap.add_argument("--name", default="XLX000")
    ap.add_argument("--echo", default="E", help="echo module")
    ap.add_argument("--dir", default=os.path.join("recordings", "parrot"))
    ap.add_argument("--decoder", help="udp:HOST[:PORT] of a DV3000 server to decode each call into a .wav")
    ap.add_argument("--dextra-port", type=int, default=30001)
    ap.add_argument("--dcs-port", type=int, default=30051)
    a = ap.parse_args()
    a.echo = a.echo.upper()[:1]
    try:
        Reflector(a).run()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
