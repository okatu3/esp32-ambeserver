# SPDX-License-Identifier: GPL-2.0-or-later
"""Turns a USBPcap capture of RS-MS3W talking to the radio's FTDI cable (FT232R, VID 0403 PID 6001) into the
log format of itap_tap.py, then runs its analysis. No virtual COM ports needed: RS-MS3W uses the real port.
Besides the serial bytes it decodes what RS-MS3W tells the FTDI chip: baud rate, data format, flow control,
DTR/RTS, latency timer (the FTDI vendor control requests).

  usb2itap.py capture.pcapng [out.jsonl] [--addr N]

  --addr N  USB device address of the cable, when the capture has no device descriptor to find it by.
Needs tshark (Wireshark) in C:\\Program Files\\Wireshark or on PATH."""
import json, os, shutil, subprocess, sys

FTDI_VID, FTDI_PID = 0x0403, 0x6001
PACKET = 64                      # full-speed bulk packet; each IN packet starts with 2 status bytes
TSHARK = shutil.which("tshark") or r"C:\Program Files\Wireshark\tshark.exe"
FIELDS = ["frame.time_relative", "usb.device_address", "usb.endpoint_address", "usb.transfer_type",
          "usb.irp_info.direction", "usb.bmRequestType", "usb.setup.bRequest", "usb.setup.wValue",
          "usb.setup.wIndex", "usb.capdata", "usb.idVendor", "usb.idProduct"]
FRAC = [0, 0.5, 0.25, 0.125, 0.375, 0.625, 0.75, 0.875]


def num(s):
    return int(s, 0) if s else None

def rows(capture):
    cmd = [TSHARK, "-r", capture, "--disable-protocol", "ftdi-ft", "-T", "fields", "-E", "separator=\t",
           "-E", "occurrence=f"]
    for f in FIELDS:
        cmd += ["-e", f]
    p = subprocess.run(cmd, capture_output=True, text=True)
    out = p.stdout
    if p.returncode != 0:
        # A capture stopped by killing USBPcapCMD ends in a cut-off packet: tshark fails but has read the rest.
        if not out.strip():
            sys.exit(f"tshark could not read {capture}: {p.stderr.strip()}")
        print(f"note: tshark: {p.stderr.strip()} (using the packets before that)")
    for line in out.splitlines():
        v = (line.split("\t") + [""] * len(FIELDS))[:len(FIELDS)]
        yield dict(zip(FIELDS, v))

def baud_of(w_value, w_index):
    div = w_value & 0x3FFF
    frac = FRAC[((w_value >> 14) & 3) | ((w_index & 1) << 2)]
    if div == 0 and frac == 0:
        return 3000000
    if div == 1 and frac == 0:
        return 2000000
    return round(3000000 / (div + frac))

def ctrl_text(req, w_value, w_index):
    if req == 0:
        return {0: "reset", 1: "purge RX", 2: "purge TX"}.get(w_value, f"reset {w_value}")
    if req == 1:
        parts = []
        if w_value & 0x0100:
            parts.append(f"DTR={w_value & 1}")
        if w_value & 0x0200:
            parts.append(f"RTS={(w_value >> 1) & 1}")
        return "set lines " + " ".join(parts)
    if req == 2:
        f = w_index >> 8
        return "flow control " + ("none" if f == 0 else "+".join(n for b, n in ((1, "RTS/CTS"), (2, "DTR/DSR"), (4, "XON/XOFF")) if f & b))
    if req == 3:
        return f"baud {baud_of(w_value, w_index)}"
    if req == 4:
        bits, par, stop = w_value & 0xFF, (w_value >> 8) & 7, (w_value >> 11) & 3
        return f"data {bits}{'NOEMS'[par] if par < 5 else '?'}{[1, 1.5, 2][stop] if stop < 3 else '?'}" + (" break" if w_value & 0x4000 else "")
    if req == 6:
        return f"event char {w_value:#06x}"
    if req == 7:
        return f"error char {w_value:#06x}"
    if req == 9:
        return f"latency timer {w_value & 0xFF} ms"
    if req == 0x0B:
        return f"bit mode {w_value:#06x}"
    return f"vendor request {req} wValue {w_value:#06x} wIndex {w_index:#06x}"

def convert(capture, out_name, addr=None):
    rs = list(rows(capture))
    if addr is None:
        # A replugged cable comes back at a new address, so several may match: take the one with bulk data.
        cands = {num(r["usb.device_address"]) for r in rs
                 if num(r["usb.idVendor"]) == FTDI_VID and num(r["usb.idProduct"]) == FTDI_PID}
        if cands:
            bulk = {a: 0 for a in cands}
            for r in rs:
                a = num(r["usb.device_address"])
                if a in bulk and num(r["usb.transfer_type"]) == 3 and r["usb.capdata"]:
                    bulk[a] += 1
            addr = max(bulk, key=bulk.get)
            if len(cands) > 1:
                print(f"note: FTDI cables at USB addresses {sorted(cands)}; using {addr} ({bulk[addr]} bulk transfers)")
    if addr is None:
        for r in rs:                   # an FTDI-only request (set baud rate) also identifies the cable
            if num(r["usb.bmRequestType"]) == 0x40 and num(r["usb.setup.bRequest"]) == 3:
                addr = num(r["usb.device_address"]); break
    if addr is None:
        sys.exit("FTDI cable not found in the capture; give its USB address with --addr")

    recs, baud, flow, status = [], None, None, None
    for r in rs:
        if num(r["usb.device_address"]) != addr:
            continue
        t = float(r["frame.time_relative"] or 0)
        ep = num(r["usb.endpoint_address"]) or 0
        ttype = num(r["usb.transfer_type"])
        data = bytes.fromhex(r["usb.capdata"].replace(":", "")) if r["usb.capdata"] else b""
        if ttype == 2 and num(r["usb.bmRequestType"]) == 0x40 and num(r["usb.irp_info.direction"]) == 0:
            req, wv, wi = num(r["usb.setup.bRequest"]), num(r["usb.setup.wValue"]) or 0, num(r["usb.setup.wIndex"]) or 0
            desc = ctrl_text(req, wv, wi)
            recs.append({"t": t, "ev": "ctrl", "desc": desc})
            if req == 3 and baud is None:
                baud = baud_of(wv, wi)
            if req == 2 and flow is None:
                flow = (wi >> 8) & 1 == 1
            if req == 1:
                ev = {"t": t, "ev": "lines"}
                if wv & 0x0100:
                    ev["dtr"] = bool(wv & 1)
                if wv & 0x0200:
                    ev["rts"] = bool(wv & 2)
                recs.append(ev)
        elif ttype == 3 and data:
            if ep & 0x80:
                payload = bytearray()
                for i in range(0, len(data), PACKET):
                    pkt = data[i:i + PACKET]
                    if len(pkt) >= 2:
                        st = pkt[0] & 0xF0          # CTS 0x10, DSR 0x20, RI 0x40, DCD 0x80
                        if st != status:
                            recs.append({"t": t, "ev": "radio_status", "cts": bool(st & 0x10), "dsr": bool(st & 0x20),
                                         "ri": bool(st & 0x40), "dcd": bool(st & 0x80)})
                            status = st
                        payload += pkt[2:]
                if payload:
                    recs.append({"t": t, "dir": "R>PC", "hex": payload.hex()})
            else:
                recs.append({"t": t, "dir": "PC>R", "hex": data.hex()})
    with open(out_name, "w") as o:
        o.write(json.dumps({"t": 0.0, "ev": "start", "pc": "RS-MS3W", "radio": f"USB address {addr}",
                            "baud": baud, "rtscts": flow, "source": os.path.basename(capture)}) + "\n")
        for r in recs:
            o.write(json.dumps(r) + "\n")
    print(f"{out_name}: {sum('hex' in r for r in recs)} data records, {sum(r.get('ev') == 'ctrl' for r in recs)} FTDI requests (device {addr})")


if __name__ == "__main__":
    a = sys.argv[1:]
    addr = None
    if "--addr" in a:
        i = a.index("--addr"); addr = int(a[i + 1]); del a[i:i + 2]
    if not a:
        print(__doc__); sys.exit(2)
    out = a[1] if len(a) > 1 else os.path.splitext(a[0])[0] + ".jsonl"
    convert(a[0], out, addr)
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import itap_tap
    itap_tap.analyze(out)
