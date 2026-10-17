# SPDX-License-Identifier: GPL-2.0-or-later
"""Self-test of usb2itap.py without a radio: builds a USBPcap capture (DLT 249) from an itap_tap.py log, the way
an FT232R cable would carry it (bulk OUT as is, bulk IN cut into 64-byte packets that each start with 2 status
bytes, status-only IN packets while idle, FTDI setup requests, a second USB device as noise), converts it back
and checks that both byte streams and the FTDI settings come out unchanged.

  usb2itap_selftest.py source.jsonl"""
import json, os, struct, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import usb2itap

FTDI, OTHER = 5, 3
irp = [0x1000]

def pkt(t, device, endpoint, transfer, info, data, stage=None, function=0x0009):
    irp[0] += 1
    hdr = struct.pack("<HQIHBHHBBI", 27 if stage is None else 28, irp[0], 0, function, info, 1, device,
                      endpoint, transfer, len(data))
    if stage is not None:
        hdr += bytes([stage])
    body = hdr + data
    sec = int(t)
    return struct.pack("<IIII", sec, int((t - sec) * 1e6), len(body), len(body)) + body

def setup(t, device, req_type, req, w_value, w_index, w_length=0):
    return pkt(t, device, 0x00, 2, 0, struct.pack("<BBHHH", req_type, req, w_value, w_index, w_length),
               stage=0, function=0x0008)

def main():
    src = sys.argv[1]
    recs = [json.loads(l) for l in open(src)]
    data = [r for r in recs if "hex" in r]
    out = [struct.pack("<IHHiIII", 0xA1B2C3D4, 2, 4, 0, 0, 65535, 249)]
    t = 0.01
    # what RS-MS3W would do when it opens the port: reset, 38400 baud, 8N1, no flow control, DTR+RTS on, latency 16 ms
    for req, wv, wi in ((0, 0, 0), (3, 0xC04E, 0), (4, 0x0008, 0), (2, 0, 0x0000), (1, 0x0303, 0), (9, 16, 0)):
        out.append(setup(t, FTDI, 0x40, req, wv, wi)); t += 0.001
    out.append(pkt(t, OTHER, 0x02, 3, 0, b"\x55" * 20))          # another device on the hub
    for i, r in enumerate(data):
        t = r["t"] + 0.1
        d = bytes.fromhex(r["hex"])
        if r["dir"] == "PC>R":
            out.append(pkt(t, FTDI, 0x02, 3, 0, d))
        else:
            framed = b"".join(b"\x31\x60" + d[k:k + 62] for k in range(0, len(d), 62))
            out.append(pkt(t, FTDI, 0x81, 3, 1, framed))
        if i % 7 == 0:
            out.append(pkt(t + 0.0005, FTDI, 0x81, 3, 1, b"\x31\x60"))   # idle IN: status bytes only
            out.append(pkt(t + 0.0006, OTHER, 0x81, 3, 1, b"\x01\x02\x03"))
    tmp = tempfile.mkdtemp()
    cap, back = os.path.join(tmp, "synthetic.pcap"), os.path.join(tmp, "back.jsonl")
    open(cap, "wb").write(b"".join(out))
    usb2itap.convert(cap, back)

    got = [json.loads(l) for l in open(back)]
    fails = 0
    for d in ("PC>R", "R>PC"):
        a = b"".join(bytes.fromhex(r["hex"]) for r in data if r["dir"] == d)
        b = b"".join(bytes.fromhex(r["hex"]) for r in got if r.get("dir") == d)
        ok = a == b
        fails += not ok
        print(f"{'PASS' if ok else 'FAIL'}  {d} stream unchanged ({len(a)} bytes in, {len(b)} bytes out)")
    start = got[0]
    ctrl = [r["desc"] for r in got if r.get("ev") == "ctrl"]
    want = ["reset", "baud 38400", "data 8N1", "flow control none", "set lines DTR=1 RTS=1", "latency timer 16 ms"]
    for ok, what in ((start["baud"] == 38400, f"baud from SET_BAUD_RATE: {start['baud']}"),
                     (start["rtscts"] is False, f"flow control from SET_FLOW_CTRL: rtscts {start['rtscts']}"),
                     (ctrl == want, f"FTDI requests decoded: {ctrl}"),
                     (start["radio"] == f"USB address {FTDI}", f"cable found by its FTDI request: {start['radio']}")):
        fails += not ok
        print(f"{'PASS' if ok else 'FAIL'}  {what}")
    print("ALL PASSED" if not fails else f"{fails} FAILED")
    sys.exit(1 if fails else 0)

main()
