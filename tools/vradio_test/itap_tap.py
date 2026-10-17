# SPDX-License-Identifier: GPL-2.0-or-later
"""Records the serial link between RS-MS3W and a real Icom radio in terminal mode (vradio/DESIGN.md, stage 1).
The tap sits in the middle: RS-MS3W opens one end of a com0com pair, the tap opens the other end and the radio,
copies every byte both ways and logs it with a timestamp. Modem lines RS-MS3W sets (RTS, DTR) are copied to the
radio and logged.

  itap_tap.py record PC_SIDE RADIO_SIDE [log.jsonl] [--rtscts]
  itap_tap.py analyze log.jsonl

  PC_SIDE / RADIO_SIDE: COMx (38400 8N1), socket://HOST:PORT (connect), or listen:PORT (wait for one TCP client).
  Example with com0com (RS-MS3W set to COM20, the pair's other end COM21, the ID-31 on COM15):
      python tools/vradio_test/itap_tap.py record COM21 COM15 id31.jsonl
  Stop with Ctrl+C; the analysis (answers to DESIGN.md 1.6) is printed and written next to the log (.txt)."""
import ctypes, json, socket, sys, threading, time

BAUD = 38400
PC_LENS = {2: 0x02, 3: 0x11, 4: 0x13, 0x29: 0x20, 0x10: 0x22}     # length -> type the PC side sends
RADIO_LENS = {3: (0x03, 0x21), 4: (0x23,), 0x10: (0x12,), 0x2C: (0x10,)}
NAMES = {0x02: "ping", 0x11: "ack of radio header", 0x13: "ack of radio voice", 0x20: "header to radio",
         0x22: "voice to radio", 0x03: "pong", 0x21: "header ack", 0x23: "voice ack", 0x12: "voice from radio",
         0x10: "header from radio"}


# ---------------------------------------------------------------- endpoints
class TcpListen:
    def __init__(self, port):
        ls = socket.socket(); ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        ls.bind(("127.0.0.1", port)); ls.listen(1)
        print(f"waiting for a TCP client on 127.0.0.1:{port} ...")
        self.s, _ = ls.accept(); ls.close()
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.s.settimeout(0.002)
    def read(self, n):
        try:
            d = self.s.recv(n)
            if not d:
                raise EOFError
            return d
        except socket.timeout:
            return b""
        except OSError:
            raise EOFError
    def write(self, d):
        self.s.sendall(d)

def open_end(spec, rtscts):
    if spec.lower().startswith("listen:"):
        return TcpListen(int(spec[7:])), False
    import serial
    if spec.lower().startswith("socket://"):
        return serial.serial_for_url(spec, timeout=0.002), False
    s = serial.Serial(spec, BAUD, timeout=0.002, rtscts=rtscts)
    return s, True


# ---------------------------------------------------------------- record
def record(pc_spec, radio_spec, logname, rtscts):
    if sys.platform == "win32":
        ctypes.windll.winmm.timeBeginPeriod(1)    # 1 ms timer: the default 15.6 ms tick delayed frames up to 36 ms
    radio, radio_serial = open_end(radio_spec, rtscts)
    pc, pc_serial = open_end(pc_spec, False)
    log = open(logname, "w")
    lock = threading.Lock()
    t0 = time.perf_counter()
    stop = threading.Event()
    def put(rec):
        rec["t"] = round(time.perf_counter() - t0, 6)
        with lock:
            log.write(json.dumps(rec) + "\n"); log.flush()
    put({"ev": "start", "pc": pc_spec, "radio": radio_spec, "baud": BAUD, "rtscts": rtscts})

    def pump(src, dst, tag):
        while not stop.is_set():
            try:
                d = src.read(4096)
            except (EOFError, OSError):
                put({"ev": "closed", "dir": tag}); stop.set(); return
            if d:
                put({"dir": tag, "hex": d.hex()})
                dst.write(d)
    threads = [threading.Thread(target=pump, args=(pc, radio, "PC>R"), daemon=True),
               threading.Thread(target=pump, args=(radio, pc, "R>PC"), daemon=True)]
    for th in threads:
        th.start()
    print(f"recording to {logname}; Ctrl+C to stop")
    last = None
    try:
        while not stop.is_set():
            if pc_serial:
                # com0com wires the other end's RTS to our CTS and DTR to our DSR: what RS-MS3W sets
                lines = (pc.cts, pc.dsr)
                if lines != last:
                    put({"ev": "lines", "rts": lines[0], "dtr": lines[1]})
                    if radio_serial:
                        if not rtscts:
                            radio.rts = lines[0]
                        radio.dtr = lines[1]
                    last = lines
            time.sleep(0.005)
    except KeyboardInterrupt:
        pass
    stop.set()
    put({"ev": "stop"})
    log.close()
    analyze(logname)


# ---------------------------------------------------------------- analyze
def frames(chunks, lens):
    """Splits one direction's byte stream into (t, kind, bytes): kind = frame / civ / junk."""
    buf, out = bytearray(), []
    for t, d in chunks:
        buf += d
        while buf:
            b = buf[0]
            if b == 0xFF:
                del buf[0]; continue
            if b == 0xFE:
                end = buf.find(b"\xfd")
                if end < 0:
                    if len(buf) > 64:
                        out.append((t, "junk", bytes(buf[:1]))); del buf[0]; continue
                    break
                out.append((t, "civ", bytes(buf[:end + 1]))); del buf[:end + 1]; continue
            if b not in lens:
                out.append((t, "junk", bytes(buf[:1]))); del buf[0]; continue
            if len(buf) < b:
                break
            out.append((t, "frame", bytes(buf[:b]))); del buf[:b]
    return out

def crc_dstar(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    return (~crc) & 0xFFFF

def describe(f):
    ty = f[1]
    s = NAMES.get(ty, f"type {ty:02X}")
    if ty in (0x20, 0x10):
        h = f[2:41]
        s += f"  flags {h[0]:02X} {h[1]:02X} {h[2]:02X}  RPT2 {h[3:11].decode('latin-1')!r} RPT1 {h[11:19].decode('latin-1')!r}" \
             f" UR {h[19:27].decode('latin-1')!r} MY {h[27:35].decode('latin-1')}/{h[35:39].decode('latin-1')}"
        if ty == 0x10:
            s += f"  crc {'ok' if crc_dstar(h) == f[41] | (f[42] << 8) else 'BAD'}  last {f[43]:02X}"
    elif ty in (0x22, 0x12):
        s += f"  counter {f[2]:3d}  seq {f[3] & 0x1F:2d}{'  END' if f[3] & 0x40 else ''}"
    elif ty in (0x21, 0x23, 0x11, 0x13, 0x03):
        s += "  " + f[2:].hex(" ")
    return s

def gaps(ts, within=None):
    """min/avg/max interval; with `within` (ms), longer gaps count as pauses between calls and are left out."""
    d = [(b - a) * 1000 for a, b in zip(ts, ts[1:])]
    pauses = 0
    if within:
        pauses = sum(x > within for x in d)
        d = [x for x in d if x <= within]
    s = f"{min(d):.1f} / {sum(d) / len(d):.1f} / {max(d):.1f} ms (min/avg/max, {len(ts)} frames" if d else "-"
    return s + (f", {pauses} pauses between calls)" if within else ")") if d else s

def analyze(logname):
    recs = [json.loads(l) for l in open(logname)]
    pc = [(r["t"], bytes.fromhex(r["hex"])) for r in recs if r.get("dir") == "PC>R" and "hex" in r]
    ra = [(r["t"], bytes.fromhex(r["hex"])) for r in recs if r.get("dir") == "R>PC" and "hex" in r]
    fp, fr = frames(pc, PC_LENS), frames(ra, RADIO_LENS)
    merged = sorted([(t, "PC>R", k, f) for t, k, f in fp] + [(t, "R>PC", k, f) for t, k, f in fr], key=lambda x: x[0])
    out = []
    say = out.append
    say(f"== {logname}")
    start = next((r for r in recs if r.get("ev") == "start"), {})
    say(f"settings: {start.get('baud')} bps, rtscts {start.get('rtscts')}")
    for r in recs:
        ev = r.get("ev")
        if ev == "lines":
            lines = " ".join(f"{k.upper()}={int(r[k])}" for k in ("rts", "dtr") if k in r)
            say(f"  {r['t']:10.3f}  RS-MS3W sets {lines}")
        elif ev == "ctrl":                       # FTDI requests, from usb2itap.py
            say(f"  {r['t']:10.3f}  RS-MS3W -> FTDI: {r['desc']}")
        elif ev == "radio_status":
            say(f"  {r['t']:10.3f}  radio side lines: CTS={int(r['cts'])} DSR={int(r['dsr'])} RI={int(r['ri'])} DCD={int(r['dcd'])}")

    say("\n-- 1. anything that is not ITAP (CI-V, unknown bytes)")
    odd = [(t, d, k, f) for t, d, k, f in merged if k != "frame"]
    for t, d, k, f in odd[:40]:
        say(f"  {t:10.3f}  {d}  {k}: {f.hex(' ')}")
    say("  none" if not odd else f"  ({len(odd)} in total)")

    say("\n-- 2. pong bytes / radio header last byte / radio header CRC")
    pongs = sorted({f.hex(" ") for _, d, k, f in merged if k == "frame" and d == "R>PC" and f[1] == 0x03})
    say(f"  pong: {pongs or 'none seen'}")
    rh = [f for _, d, k, f in merged if k == "frame" and d == "R>PC" and f[1] == 0x10]
    say(f"  radio headers: {len(rh)}, last byte {sorted({f'{f[43]:02X}' for f in rh})}, "
        f"CRC ok {sum(crc_dstar(f[2:41]) == f[41] | (f[42] << 8) for f in rh)}/{len(rh)}")

    say("\n-- 3. timing")
    pings = [t for t, d, k, f in merged if k == "frame" and d == "PC>R" and f[1] == 0x02]
    say(f"  pings from RS-MS3W: {gaps(pings)}")
    rv = [t for t, d, k, f in merged if k == "frame" and d == "R>PC" and f[1] == 0x12]
    say(f"  voice from radio:   {gaps(rv, 200)}")
    pv = [t for t, d, k, f in merged if k == "frame" and d == "PC>R" and f[1] == 0x22]
    say(f"  voice to radio:     {gaps(pv, 200)}")
    acks = [f[1] for _, d, k, f in merged if k == "frame" and d == "PC>R" and f[1] in (0x11, 0x13)]
    say(f"  RS-MS3W acknowledges the radio's frames (0x11/0x13): {len(acks)} acks for {len(rh)} headers + {len(rv)} voice")
    # does the radio wait for an ack before its next voice frame? does RS-MS3W wait for the radio's ack?
    lat = []
    pend = None
    for t, d, k, f in merged:
        if k != "frame":
            continue
        if d == "PC>R" and f[1] in (0x20, 0x22):
            pend = t
        elif d == "R>PC" and f[1] in (0x21, 0x23) and pend is not None:
            lat.append((t - pend) * 1000); pend = None
    if lat:
        say(f"  radio answers RS-MS3W's frames in {min(lat):.1f} / {sum(lat) / len(lat):.1f} / {max(lat):.1f} ms")

    say("\n-- 4. all frames")
    for t, d, k, f in merged:
        if k == "frame" and f[1] in (0x12, 0x22, 0x13, 0x23) and not (f[1] in (0x12, 0x22) and (f[3] & 0x40 or f[3] & 0x1F == 0)):
            continue                      # voice/acks only at superframe starts and ends, to keep it readable
        say(f"  {t:10.3f}  {d}  {describe(f) if k == 'frame' else k + ' ' + f.hex(' ')}")
    text = "\n".join(out)
    print(text)
    with open(logname.rsplit(".", 1)[0] + ".txt", "w", encoding="utf-8") as o:
        o.write(text + "\n")


if __name__ == "__main__":
    a = sys.argv[1:]
    if len(a) >= 3 and a[0] == "record":
        rt = "--rtscts" in a
        a = [x for x in a if x != "--rtscts"]
        record(a[1], a[2], a[3] if len(a) > 3 else time.strftime("itap_%Y%m%d_%H%M%S.jsonl"), rt)
    elif len(a) == 2 and a[0] == "analyze":
        analyze(a[1])
    else:
        print(__doc__); sys.exit(2)
