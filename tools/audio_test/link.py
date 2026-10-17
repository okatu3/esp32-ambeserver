# SPDX-License-Identifier: GPL-2.0-or-later
"""Link to the DV3000 server for the test tools: a COM port (USB lines) or UDP like BlueDV ("udp:HOST[:PORT]",
e.g. udp:127.0.0.1 for the PC server, udp:192.168.0.100 for the Wi-Fi board). Over UDP every write() must be
exactly one DV3000 packet (one datagram), as BlueDV sends them."""
import socket, time


class UdpLink:
    def __init__(self, host, port, timeout):
        self.addr = (host, port)
        self.timeout = timeout
        self.u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    in_waiting = 0                      # read() returns whole datagrams; callers accumulate

    def write(self, pkt):
        self.u.sendto(pkt, self.addr)

    def read(self, n=1):
        self.u.settimeout(self.timeout)
        out = b""
        try:
            out = self.u.recv(65536)
            self.u.settimeout(0)        # then drain what is already queued, without waiting
            while len(out) < n:
                out += self.u.recv(65536)
        except (socket.timeout, BlockingIOError, OSError):
            pass
        return out

    def close(self):
        self.u.close()


def open_link(name, timeout):
    if name.lower().startswith("udp:"):
        host, _, port = name[4:].partition(":")
        return UdpLink(host, int(port or 2460), timeout)
    import serial
    s = serial.Serial(); s.port = name; s.baudrate = 460800; s.timeout = timeout; s.dtr = False; s.rts = False
    s.open()
    return s
