# SPDX-License-Identifier: GPL-2.0-or-later
"""Stage-0 test of the virtual radio (vradio/DESIGN.md): plays the PC side of the Icom Terminal/Access Point
serial link, the way QnetGateway's QnetITAP and DStarRepeater's IcomController do it, against itap_sim.exe
(the radio on TCP, parrot mode). Written from the protocol description, independently of the C code.

  itap_host.py [HOST:PORT | COMx] [--no-reply]        default 127.0.0.1:20001
  COMx: the radio is on a COM port (e.g. vradio.exe on COM21, this tool on COM20 of the com0com pair).
  --no-reply: the radio does not send anything back (vradio.exe is receive only); skip the reply checks.

Checks: polls/pings and pongs, junk and CI-V resilience, a call PC -> radio (header, 3 superframes with sync
and slow-data message, end frame) acknowledged within QnetITAP's 60 ms, then the radio's reply: header CRC and
fields, ordinal counters, superframe positions, sync, the AMBE frames echoed in order, the slow-data message,
end frame, 20 ms pacing. Every write is cut into random pieces (a serial port does not keep frame boundaries)."""
import os, random, socket, sys, threading, time, queue

ARGS = [a for a in sys.argv[1:] if not a.startswith("--")]
NO_REPLY = "--no-reply" in sys.argv
# --ambe=FILE: the first call carries these real AMBE frames (9 bytes each, from make_ambe.py) instead of random ones
AMBE_FILE = next((a[7:] for a in sys.argv if a.startswith("--ambe=")), None)
REAL_AMBE = []
if AMBE_FILE:
    d = open(AMBE_FILE, "rb").read()
    REAL_AMBE = [d[i:i + 9] for i in range(0, len(d) - 8, 9)]
ADDR = ARGS[0] if ARGS else "127.0.0.1:20001"
host, _, port = ADDR.partition(":")
ACK_WAIT = 0.06                               # QnetITAP gives up on the radio after 60 ms (terminal mode)
SYNC = bytes([0x55, 0x2D, 0x16])
# Last-frame payloads as recorded on 2026-10-17 (not the air end pattern 55 55 55 55 C8 7A ...)
END = bytes([0x55, 0xC8, 0x7A] + [0x55] * 9)          # what RS-MS3W sends to the radio
RADIO_END = bytes([0x55, 0xC8, 0x7A] + [0] * 9)       # what the ID-31 sends
SCR = bytes([0x70, 0x4F, 0x93])
RADIO_LENS = {3, 4, 0x10, 0x2C}               # what a radio sends (DStarRepeater's getResponse)

failures = []
def check(ok, what):
    print(("PASS  " if ok else "FAIL  ") + what)
    if not ok:
        failures.append(what)

def crc_dstar(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    return (~crc) & 0xFFFF

def field(s, n):
    return s.upper().ljust(n)[:n].encode()

class SerialSock:
    """A COM port with the two socket calls Link uses (38400 8N1, like RS-MS3W)."""
    def __init__(self, name):
        import serial
        self.p = serial.Serial(name, 38400, timeout=0.02)
    def recv(self, n):
        while True:                          # never b"": that would mean "closed" to the reader
            d = self.p.read(max(1, min(n, self.p.in_waiting)))
            if d:
                return d
    def sendall(self, d):
        self.p.write(d)

class Link:
    def __init__(self):
        if ADDR.upper().startswith("COM"):
            self.s = SerialSock(ADDR)
        elif ADDR.upper().startswith("CNC"):          # com0com's own port names (CNCA0 / CNCB0)
            self.s = SerialSock("\\\\.\\" + ADDR)
        else:
            self.s = socket.create_connection((host, int(port)))
            self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.q = queue.Queue()
        self.ff_run, self.after_frame = 0, False
        threading.Thread(target=self.reader, daemon=True).start()

    def reader(self):
        buf = b""
        while True:
            try:
                d = self.s.recv(4096)
            except OSError:
                return
            if not d:
                return
            buf += d
            while buf:
                if buf[0] == 0xFF:
                    # The radio answers each poll with FF FF FF (ID-31, recorded 2026-10-17); the 0xFF after a
                    # frame is only its terminator.
                    if self.after_frame:
                        self.after_frame = False
                    else:
                        self.ff_run += 1
                        if self.ff_run == 3:
                            self.ff_run = 0
                            self.q.put((time.perf_counter(), b"POLL-ECHO"))
                    buf = buf[1:]
                    continue
                self.ff_run = 0
                if buf[0] not in RADIO_LENS:
                    self.q.put((time.perf_counter(), b"BAD:" + buf[:1]))
                    buf = buf[1:]
                    continue
                if len(buf) < buf[0]:
                    break
                self.q.put((time.perf_counter(), buf[:buf[0]]))
                buf = buf[buf[0]:]
                self.after_frame = True

    def write(self, frame, term=True):
        data = frame + (b"\xff" if term else b"")
        i = 0
        while i < len(data):                  # random pieces, like a serial port delivering bytes
            k = random.randint(1, 7)
            self.s.sendall(data[i:i + k])
            i += k

    def get(self, timeout):
        try:
            return self.q.get(timeout=timeout)
        except queue.Empty:
            return None, None

    def expect(self, prefix, timeout, what):
        t0 = time.perf_counter()
        t, f = self.get(timeout)
        ok = f is not None and f.startswith(prefix)
        check(ok, f"{what} ({'%.1f ms' % ((t - t0) * 1000) if t else 'nothing'}{'' if ok or f is None else ', got ' + f.hex(' ')})")
        return f

def build_frames(n, msg, real=None):
    """n voice frames as a radio/PC sends them: sync at position 0, message in positions 1..8."""
    out = []
    msg = msg.ljust(20)[:20].encode()
    for i in range(n):
        ambe = real[i] if real else os.urandom(9)
        pos = i % 21
        if pos == 0:
            sd = SYNC
        else:
            raw = b"\x66\x66\x66"
            if pos <= 8:
                part = (pos - 1) // 2
                c = msg[part * 5:part * 5 + 5]
                raw = bytes([0x40 | part]) + c[:2] if pos & 1 else c[2:5]
            sd = bytes(a ^ b for a, b in zip(raw, SCR))
        out.append((pos, ambe + sd))
    return out

def decode_message(frames):
    """Short message from the slow data of 12-byte frames that start at superframe position 0."""
    msg = [" "] * 20
    for i in range(1, len(frames) - 1):
        pos = i % 21
        if pos and pos & 1:
            a = bytes(x ^ y for x, y in zip(frames[i][9:], SCR))
            b = bytes(x ^ y for x, y in zip(frames[i + 1][9:], SCR))
            if a[0] & 0xF0 == 0x40 and a[0] & 0x0F < 4:
                p = a[0] & 0x0F
                msg[p * 5:p * 5 + 5] = (a[1:] + b).decode("latin-1")
    return "".join(msg).rstrip()

def call_to_radio(L, nframes, msg, real=None):
    hdr = bytes([0, 0, 0]) + field("JR3VH  G", 8) + field("JR3VH  B", 8) + field("CQCQCQ", 8) \
        + field("JA3TST", 8) + field("TEST", 4)
    L.write(bytes([0x29, 0x20]) + hdr)
    L.expect(b"\x03\x21\x00", ACK_WAIT, "header PC->radio acknowledged within 60 ms")
    L.expect(b"\x03\x03\x01", ACK_WAIT, "then a pong with status 01 (receiving), unasked, like the ID-31")
    frames = build_frames(nframes, msg, real)
    late = bad = 0
    for counter, (pos, f) in enumerate(frames):
        L.write(bytes([0x10, 0x22, counter & 0xFF, pos]) + f)
        t, a = L.get(ACK_WAIT)
        if a is None:
            late += 1
        elif a != bytes([4, 0x23, counter & 0xFF, 0]):
            bad += 1
    check(late == 0 and bad == 0, f"{nframes} voice frames acknowledged with their counter within 60 ms (late {late}, wrong {bad})")
    L.write(bytes([0x10, 0x22, nframes & 0xFF, (nframes % 21) | 0x40]) + END)
    L.expect(bytes([4, 0x23, nframes & 0xFF, 0]), ACK_WAIT, "end frame acknowledged")
    L.expect(b"\x03\x03\x00", 0.5, "then a pong with status 00 (idle again)")
    return [f for _, f in frames]

def reply_from_radio(L, sent, expect_msg):
    if NO_REPLY:
        t, f = L.get(1.0)
        check(f is None, "radio stays silent after the call (receive only)" + ("" if f is None else f": got {f.hex(' ')}"))
        return
    t, f = L.get(2.0)
    ok = f is not None and len(f) == 0x2C and f[1] == 0x10
    check(ok, "radio sends its header (length 0x2C, type 0x10)")
    if not ok:
        return
    h = f[2:41]
    check(crc_dstar(h) == f[41] | (f[42] << 8), "header CRC (D-STAR CRC-CCITT, low byte first)")
    check(h[3:11] == field("DIRECT", 8) and h[11:19] == field("DIRECT", 8), "RPT1/RPT2 = DIRECT (terminal mode)")
    check(h[19:27] == field("JA3TST", 8), f"UR = the caller ({h[19:27]!r})")
    check(h[27:35] == field("JA0VRD", 8) and h[35:39] == field("VRAD", 4), f"MY/suffix ({h[27:35]!r}/{h[35:39]!r})")
    L.write(b"\x03\x11\x00")                  # QnetITAP acknowledges the radio's header

    got, times, counters, seqs, end = [], [], [], [], None
    while True:
        t, f = L.get(1.0)
        if f is None:
            break
        if len(f) != 0x10 or f[1] != 0x12:
            check(False, f"unexpected frame during the reply: {f.hex(' ')}")
            continue
        L.write(bytes([0x04, 0x13, f[2], 0x00]))   # and each voice frame
        if f[3] & 0x40:
            end = f
            break
        got.append(f[4:16]); times.append(t); counters.append(f[2]); seqs.append(f[3])
    check(len(got) == len(sent), f"reply has {len(got)} voice frames (sent {len(sent)})")
    check(counters == [i & 0xFF for i in range(len(got))], "ordinal counters 0, 1, 2 ... from the header")
    check(seqs == [i % 21 for i in range(len(got))], "superframe positions 0..20")
    check(all(g[9:] == SYNC for i, g in enumerate(got) if i % 21 == 0), "sync pattern at every position 0")
    check([g[:9] for g in got] == [s[:9] for s in sent], "AMBE frames echoed unchanged and in order")
    m = decode_message(got)
    check(m == expect_msg, f"slow-data message \"{m}\" (expected \"{expect_msg}\")")
    check(end is not None and end[4:16] == RADIO_END and end[2] == len(got) & 0xFF and (end[3] & 0x1F) == len(got) % 21,
          "end frame: flag 0x40, next counter and position, 55 C8 7A 00.. like the ID-31")
    if len(times) > 1:
        d = [(b - a) * 1000 for a, b in zip(times, times[1:])]
        span = (times[-1] - times[0]) * 1000 / (len(times) - 1)
        check(19.0 <= span <= 21.0, f"paced in real time: {span:.2f} ms per frame")
        check(max(d) < 30.0 and min(d) > 10.0, f"steady pacing: gaps {min(d):.1f} .. {max(d):.1f} ms (want 10 .. 30)")

def main():
    random.seed(1)
    L = Link()
    # Connection start as RS-MS3W does it (recorded with an ID-31): a poll FF FF FF every ~109 ms (faster here)
    # until the radio has answered 10 of them with FF FF FF, then pings.
    echoes = polls = 0
    while echoes < 10 and polls < 30:
        L.write(b"\xff\xff", term=True)
        polls += 1
        t, f = L.get(0.05)
        if f == b"POLL-ECHO":
            echoes += 1
        elif f is not None:
            check(False, f"unexpected answer to a poll: {f.hex(' ')}")
    check(echoes == 10 and polls == 10, f"every poll answered with FF FF FF ({echoes} answers to {polls} polls)")
    for i in range(3):
        L.write(b"\x02\x02")
        L.expect(b"\x03\x03", 0.05, f"ping {i + 1} answered with pong")

    L.write(b"\xfe\xfe\x88\xe0\x19\x00\xfd", term=False)   # CI-V "read transceiver ID": not ITAP
    L.write(b"\x55\x07\x99", term=False)                    # line noise
    L.write(b"\x02\x02")
    L.expect(b"\x03\x03", 0.05, "still in step after a CI-V frame and junk")

    sent = call_to_radio(L, len(REAL_AMBE) or 63, "HELLO FROM TEST 123", REAL_AMBE or None)
    reply_from_radio(L, sent, "ECHO HELLO FROM TEST")

    print("-- second, shorter call (state reset between calls) --")
    sent = call_to_radio(L, 10, "")
    reply_from_radio(L, sent, "ECHO")

    L.write(b"\x02\x02")
    L.expect(b"\x03\x03", 0.05, "pong after the calls")
    print(f"\n{'ALL PASSED' if not failures else str(len(failures)) + ' FAILED'}")
    sys.exit(1 if failures else 0)

main()
