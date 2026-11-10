# SPDX-License-Identifier: GPL-2.0-or-later
"""A private YSF reflector for tests (ysf_pc/README.md): answers polls like YSFReflector, relays every YSFD frame
to the other linked stations, and plays every call back to its sender 1 s after it ends (same frames, 100 ms apart,
gateway field "PARROT"), so ysf_cli / ysf_pc hear their own transmission the way others would.

  ysf_parrot.py [--bind 127.0.0.1] [--port 42000]

Clients use host 127.0.0.1 (or this PC's address with --bind 0.0.0.0). Nothing here talks to the internet."""
import argparse, socket, threading, time

CLIENT_TIMEOUT = 60.0
STREAM_TIMEOUT = 1.0


def log(msg):
    print(time.strftime("%H:%M:%S ") + msg, flush=True)


def call(b):
    return b.decode("latin-1").rstrip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bind", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=42000)
    a = ap.parse_args()
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind((a.bind, a.port))
    sock.settimeout(0.05)
    clients = {}          # addr -> (callsign, last seen)
    streams = {}          # addr -> [frames], last time
    lock = threading.Lock()
    log("YSF parrot on %s:%d" % (a.bind, a.port))

    def replay(addr, frames):
        time.sleep(1.0)
        log("  replaying %d frames to %s" % (len(frames), clients.get(addr, ("?",))[0]))
        for f in frames:
            f = bytearray(f)
            f[4:14] = b"PARROT    "
            with lock:
                sock.sendto(bytes(f), addr)
            time.sleep(0.1)

    while True:
        try:
            data, addr = sock.recvfrom(512)
        except socket.timeout:
            data = None
        except ConnectionResetError:     # Windows: ICMP "port unreachable" from a client that has gone
            continue
        now = time.time()
        for ad in list(streams):
            frames, last = streams[ad]
            if now - last > STREAM_TIMEOUT:
                del streams[ad]
                log("  stream from %s ended without a terminator (%d frames)" % (clients.get(ad, ("?",))[0], len(frames)))
                threading.Thread(target=replay, args=(ad, frames), daemon=True).start()
        for ad in [ad for ad, (_, t) in clients.items() if now - t > CLIENT_TIMEOUT]:
            log("%s timed out" % clients.pop(ad)[0])
        if data is None:
            continue
        if data[:4] == b"YSFP" and len(data) >= 14:
            if addr not in clients:
                log("%s linked from %s:%d" % (call(data[4:14]), addr[0], addr[1]))
            clients[addr] = (call(data[4:14]), now)
            with lock:
                sock.sendto(b"YSFPREFLECTOR ", addr)
        elif data[:4] == b"YSFU":
            if addr in clients:
                log("%s unlinked" % clients.pop(addr)[0])
        elif data[:4] == b"YSFD" and len(data) == 155:
            if addr not in clients:
                continue
            clients[addr] = (clients[addr][0], now)
            if addr not in streams:
                log("call from %s (source %s, dest %s)" % (call(data[4:14]), call(data[14:24]), call(data[24:34])))
                streams[addr] = [[], now]
            streams[addr][0].append(data)
            streams[addr][1] = now
            for other in clients:
                if other != addr:
                    with lock:
                        sock.sendto(data, other)
            if data[34] & 1:
                frames = streams.pop(addr)[0]
                log("  end: %d frames (%.1f s)" % (len(frames), (len(frames) - 2) * 0.1))
                threading.Thread(target=replay, args=(addr, frames), daemon=True).start()


if __name__ == "__main__":
    main()
