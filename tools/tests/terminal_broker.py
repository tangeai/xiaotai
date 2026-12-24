# SPDX-License-Identifier: MIT
"""Loopback only. Keep packet expectations independent of the port implementation."""
import socketserver
import subprocess
import threading


def remaining(n):
    out = bytearray()
    while n > 127:
        out.append(n % 128 | 128)
        n //= 128
    return bytes(out) + bytes([n])


class Exchange(socketserver.StreamRequestHandler):
    def packet(self, op):
        assert self.rfile.read(1) == bytes([op])
        return self.rfile.read(self.rfile.read(1)[0])

    def handle(self):
        self.request.settimeout(12)
        first = self.rfile.peek(1)
        if first[:1] == b"P":
            while self.rfile.readline() == b"POST /echo HTTP/1.1\r\n":
                while self.rfile.readline() not in (b"", b"\r\n"):
                    pass
                assert self.rfile.read(1) == b"p"
                self.wfile.write(b"HTTP/1.1 200 OK\r\nContent-Length: 4\r\nContent-Type: text/plain\r\n\r\nping")
            return
        assert b"test" in self.packet(0x10)
        self.wfile.write(b"\x20\x02\x00\x00")
        sub = self.packet(0x82)
        assert b"test/update" in sub and b"test/cmd" in sub
        self.wfile.write(b"\x90\x04" + sub[:2] + b"\x01\x80")
        msg = self.packet(0x32)
        assert msg[:9] == b"\x00\x07test/up" and msg[11:] == b"ok"
        self.wfile.write(b"\x40\x02" + msg[9:11])
        body = b"\x00\x0btest/update" + b"Z"*1301
        self.wfile.write(b"\x30" + remaining(len(body)) + body)
        self.rfile.read(2)


def exercise(binary, runner=()):
    with socketserver.ThreadingTCPServer(("127.0.0.1", 0), Exchange) as server:
        owner = threading.Thread(target=server.serve_forever)
        owner.start()
        try:
            subprocess.run([*runner, str(binary), str(server.server_address[1])], check=True, timeout=40)
        finally:
            server.shutdown()
            owner.join()
