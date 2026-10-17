# SPDX-License-Identifier: GPL-2.0-or-later
"""Makes real D-STAR AMBE for the vradio tests with a DV3000 server (pc_server or the ESP32), and the reference:
the same AMBE decoded by that server.

  make_ambe.py input.wav out.ambe reference.wav [udp:HOST[:PORT]]      default udp:127.0.0.1:2460

out.ambe: the 9-byte frames back to back. The decoder is reset before decoding (as vradio resets it at each
call) and no output gain is set, so vradio -g 0 must give reference.wav sample for sample."""
import socket, struct, sys, wave

src, out_ambe, out_ref = sys.argv[1:4]
spec = sys.argv[4] if len(sys.argv) > 4 else "udp:127.0.0.1:2460"
host, _, port = spec[4:].partition(":")
addr = (host, int(port or 2460))
u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
u.settimeout(1.0)

def xfer(pkt, want_type):
    u.sendto(pkt, addr)
    while True:
        r = u.recv(4096)
        if r[0] == 0x61 and r[3] == want_type:
            return r

RESET = bytes.fromhex("6100010033")
RATEP = bytes.fromhex("61000d000a013007634000000000000048")
w = wave.open(src)
assert w.getframerate() == 8000 and w.getsampwidth() == 2 and w.getnchannels() == 1, "need 8 kHz 16-bit mono"
pcm = w.readframes(w.getnframes())
n = len(pcm) // 320

xfer(RESET, 0x00); xfer(RATEP, 0x00)
ambe = []
for k in range(n):
    samples = struct.unpack("<160h", pcm[k * 320:(k + 1) * 320])
    r = xfer(b"\x61\x01\x42\x02\x00\xa0" + struct.pack(">160h", *samples), 0x01)
    ambe.append(r[6:15])
open(out_ambe, "wb").write(b"".join(ambe))

xfer(RESET, 0x00); xfer(RATEP, 0x00)
dec = []
for a in ambe:
    r = xfer(b"\x61\x00\x0b\x01\x01\x48" + a, 0x02)
    dec += struct.unpack(">160h", r[6:326])
o = wave.open(out_ref, "wb"); o.setnchannels(1); o.setsampwidth(2); o.setframerate(8000)
o.writeframes(struct.pack(f"<{len(dec)}h", *dec)); o.close()
print(f"{n} frames -> {out_ambe}, reference decode -> {out_ref}")
