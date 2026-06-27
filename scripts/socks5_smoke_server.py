#!/usr/bin/env python3
"""Tiny SOCKS5 smoke-test proxy for MrHakOS QEMU tests.

It implements just enough RFC 1928 no-auth CONNECT to verify that the guest
can negotiate SOCKS5, send a domain target without local DNS, and exchange
application bytes through the tunnel.  It intentionally does not forward to the
requested destination; instead it returns a deterministic HTTP response so the
Makefile can assert on serial output without depending on the public internet.
"""
import socket
import struct
import sys

out_path = sys.argv[1] if len(sys.argv) > 1 else "bin/socks5-received.log"
port = int(sys.argv[2]) if len(sys.argv) > 2 else 1080


def recv_exact(conn, n):
    data = b""
    while len(data) < n:
        chunk = conn.recv(n - len(data))
        if not chunk:
            raise ConnectionError("short read")
        data += chunk
    return data


def read_socks_address(conn, atyp):
    if atyp == 0x01:  # IPv4
        raw = recv_exact(conn, 4)
        return socket.inet_ntoa(raw)
    if atyp == 0x03:  # domain
        size = recv_exact(conn, 1)[0]
        return recv_exact(conn, size).decode("ascii", "replace")
    if atyp == 0x04:  # IPv6
        raw = recv_exact(conn, 16)
        return socket.inet_ntop(socket.AF_INET6, raw)
    raise ValueError(f"unsupported ATYP {atyp:#x}")


with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as server:
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind(("0.0.0.0", port))
    server.listen(1)
    server.settimeout(60)
    conn, addr = server.accept()
    with conn:
        conn.settimeout(10)

        # Greeting: VER, NMETHODS, METHODS...
        ver, nmethods = recv_exact(conn, 2)
        methods = recv_exact(conn, nmethods)
        if ver != 0x05 or 0x00 not in methods:
            conn.sendall(b"\x05\xff")
            raise SystemExit(1)
        conn.sendall(b"\x05\x00")

        # CONNECT request: VER CMD RSV ATYP DST.ADDR DST.PORT
        ver, cmd, _rsv, atyp = recv_exact(conn, 4)
        dest = read_socks_address(conn, atyp)
        dest_port = struct.unpack("!H", recv_exact(conn, 2))[0]
        if ver != 0x05 or cmd != 0x01:
            conn.sendall(b"\x05\x07\x00\x01\x00\x00\x00\x00\x00\x00")
            raise SystemExit(1)

        # Success reply with bound address 0.0.0.0:port.
        conn.sendall(b"\x05\x00\x00\x01\x00\x00\x00\x00" + struct.pack("!H", port))
        app = conn.recv(2048)
        body = b"hello-through-socks5\n"
        http = (
            b"HTTP/1.0 200 OK\r\n"
            b"Content-Type: text/plain\r\n"
            b"Content-Length: " + str(len(body)).encode("ascii") + b"\r\n"
            b"Connection: close\r\n\r\n" + body
        )
        conn.sendall(http)

with open(out_path, "wb") as f:
    f.write(f"client={addr[0]}:{addr[1]}\n".encode("ascii"))
    f.write(f"dest={dest}:{dest_port}\n".encode("ascii"))
    f.write(app)
    f.write(b"\n")
