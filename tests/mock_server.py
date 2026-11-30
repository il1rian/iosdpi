#!/usr/bin/env python3
"""mock_server.py - stdlib-only TLS/HTTP origin and proxy test client.

Subcommands:
  serve  --port 0 --certdir DIR --portfile FILE --capture FILE
  client --proxy HOST:PORT --mode http|socks5 --target HOST:PORT
         [--sni NAME] [--path /] [--concurrency N]
  client-http --proxy HOST:PORT --target HOST:PORT [--url URL]
  abrupt --proxy HOST:PORT --target HOST:PORT [--count N]

The server auto-detects TLS (first byte 0x16) versus plain HTTP.  The first
accepted connection is captured: one "<recv length>\\n" line per read plus the
raw byte stream in "<capture>.raw".
"""

import argparse
import os
import socket
import ssl
import subprocess
import sys
import threading

CAPTURE_LOCK = threading.Lock()


class Capture:
    def __init__(self, path):
        self.path = path
        self.raw_path = path + ".raw"
        self.lock = threading.Lock()
        self.claimed = False

    def claim(self):
        with self.lock:
            if self.claimed:
                return False
            self.claimed = True
            with open(self.path, "wb"):
                pass
            with open(self.raw_path, "wb"):
                pass
            return True

    def add(self, data):
        if not data:
            return
        with self.lock:
            with open(self.path, "ab") as f:
                f.write(("%d\n" % len(data)).encode("ascii"))
            with open(self.raw_path, "ab") as f:
                f.write(data)


def ensure_cert(certdir):
    cert = os.path.join(certdir, "cert.pem")
    key = os.path.join(certdir, "key.pem")
    if os.path.isfile(cert) and os.path.isfile(key):
        return cert, key
    os.makedirs(certdir, exist_ok=True)
    subprocess.run(
        [
            "openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
            "-subj", "/CN=localhost", "-keyout", key, "-out", cert,
            "-days", "1",
        ],
        check=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    return cert, key


def flush_outgoing(conn, outgoing):
    data = outgoing.read()
    if data:
        conn.sendall(data)


class CapturingSocket:
    """Wrapper that captures all recv data before passing to TLS layer."""
    def __init__(self, sock, cap):
        self._sock = sock
        self._cap = cap
        # Delegate socket attributes needed by SSL module
        self.family = sock.family
        self.type = sock.type
        self.proto = sock.proto
    
    def recv(self, bufsize, flags=0):
        data = self._sock.recv(bufsize, flags)
        if data and self._cap is not None:
            self._cap.add(data)
        return data
    
    def sendall(self, data):
        return self._sock.sendall(data)
    
    def settimeout(self, timeout):
        return self._sock.settimeout(timeout)
    
    def close(self):
        return self._sock.close()
    
    def fileno(self):
        return self._sock.fileno()
    
    def getpeername(self):
        return self._sock.getpeername()
    
    def getsockname(self):
        return self._sock.getsockname()
    
    def setsockopt(self, level, optname, value):
        return self._sock.setsockopt(level, optname, value)
    
    def getsockopt(self, level, optname, buflen=None):
        # SSL module checks SO_TYPE to ensure it's a stream socket
        if level == socket.SOL_SOCKET and optname == socket.SO_TYPE:
            return socket.SOCK_STREAM
        if buflen is None:
            buflen = 256
        return self._sock.getsockopt(level, optname, buflen)
    
    def gettimeout(self):
        return self._sock.gettimeout()
    
    def detach(self):
        return self._sock.detach()


def serve_tls(conn, cert, key, cap):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, key)
    
    # Wrap socket to capture raw data
    capturing_conn = CapturingSocket(conn, cap)
    capturing_conn.settimeout(10.0)
    
    try:
        tls = ctx.wrap_socket(capturing_conn, server_side=True)
        request = b""
        while b"\r\n\r\n" not in request:
            data = tls.recv(65536)
            if not data:
                break
            request += data
            if len(request) > 65536:
                break
        response = (
            b"HTTP/1.1 200 OK\r\n"
            b"Content-Type: text/plain\r\n"
            b"Content-Length: 2\r\n"
            b"Connection: close\r\n\r\nOK"
        )
        tls.sendall(response)
    except (ssl.SSLError, OSError, socket.timeout):
        pass
    finally:
        try:
            conn.close()
        except OSError:
            pass


def serve_plain(conn, cap):
    conn.settimeout(5.0)
    request = b""
    while b"\r\n\r\n" not in request:
        try:
            data = conn.recv(65536)
        except (socket.timeout, ConnectionResetError, OSError):
            return
        if not data:
            return
        if cap is not None:
            cap.add(data)
        request += data
        if len(request) > 65536:
            break
    try:
        conn.sendall(
            b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\n"
            b"Connection: close\r\n\r\nOK"
        )
    except OSError:
        pass


def handle_conn(conn, cert, key, cap):
    is_capture = cap.claim()
    active_cap = cap if is_capture else None
    try:
        first = conn.recv(1, socket.MSG_PEEK)
        if not first:
            return
        if first[0] == 0x16:
            serve_tls(conn, cert, key, active_cap)
        else:
            serve_plain(conn, active_cap)
    except (OSError, ssl.SSLError):
        pass
    finally:
        try:
            conn.close()
        except OSError:
            pass


def cmd_serve(args):
    cert, key = ensure_cert(args.certdir)
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", args.port))
    listener.listen(128)
    port = listener.getsockname()[1]
    with open(args.portfile, "w", encoding="ascii") as f:
        f.write(str(port))
        f.flush()
        os.fsync(f.fileno())
    cap = Capture(args.capture)
    while True:
        try:
            conn, _ = listener.accept()
        except OSError:
            continue
        t = threading.Thread(
            target=handle_conn, args=(conn, cert, key, cap), daemon=True
        )
        t.start()


def parse_hostport(s):
    if s.startswith("["):
        end = s.index("]")
        host = s[1:end]
        rest = s[end + 1:]
        port = int(rest[1:]) if rest.startswith(":") else 0
        return host, port
    host, _, port = s.rpartition(":")
    if not host:
        return s, 0
    return host, int(port)


def connect_proxy_http(proxy, target):
    phost, pport = parse_hostport(proxy)
    thost, tport = parse_hostport(target)
    s = socket.create_connection((phost, pport), timeout=15)
    req = (
        "CONNECT %s:%d HTTP/1.1\r\nHost: %s:%d\r\n\r\n"
        % (thost, tport, thost, tport)
    ).encode("ascii")
    s.sendall(req)
    resp = b""
    while b"\r\n\r\n" not in resp:
        data = s.recv(4096)
        if not data:
            s.close()
            raise RuntimeError("proxy closed during CONNECT")
        resp += data
    line = resp.split(b"\r\n", 1)[0]
    if b" 200 " not in line:
        s.close()
        raise RuntimeError("CONNECT failed: %r" % line)
    return s


def connect_proxy_socks5(proxy, target):
    phost, pport = parse_hostport(proxy)
    thost, tport = parse_hostport(target)
    s = socket.create_connection((phost, pport), timeout=15)
    s.sendall(b"\x05\x01\x00")
    reply = s.recv(2)
    if len(reply) != 2 or reply[0] != 0x05 or reply[1] != 0x00:
        s.close()
        raise RuntimeError("SOCKS5 greeting rejected: %r" % reply)

    try:
        import ipaddress

        ip = ipaddress.ip_address(thost)
        if ip.version == 4:
            addr = b"\x01" + ip.packed
        else:
            addr = b"\x04" + ip.packed
    except ValueError:
        encoded = thost.encode("idna")
        addr = b"\x03" + bytes([len(encoded)]) + encoded
    req = b"\x05\x01\x00" + addr + bytes([(tport >> 8) & 0xFF, tport & 0xFF])
    s.sendall(req)
    head = s.recv(4)
    if len(head) != 4 or head[0] != 0x05 or head[1] != 0x00:
        s.close()
        raise RuntimeError("SOCKS5 request failed: %r" % head)
    atyp = head[3]
    if atyp == 0x01:
        need = 6
    elif atyp == 0x04:
        need = 18
    elif atyp == 0x03:
        ln = s.recv(1)
        if not ln:
            s.close()
            raise RuntimeError("SOCKS5 truncated reply")
        need = ln[0] + 2
    else:
        s.close()
        raise RuntimeError("SOCKS5 bad ATYP %r" % atyp)
    rest = b""
    while len(rest) < need:
        data = s.recv(need - len(rest))
        if not data:
            s.close()
            raise RuntimeError("SOCKS5 truncated reply")
        rest += data
    return s


def tls_get(conn, sni, path):
    ctx = ssl._create_unverified_context()
    ss = ctx.wrap_socket(conn, server_hostname=sni)
    ss.settimeout(20)
    request = (
        "GET %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n"
        % (path, sni)
    ).encode("ascii")
    ss.sendall(request)
    data = b""
    while True:
        try:
            chunk = ss.recv(65536)
        except (socket.timeout, ssl.SSLError, OSError):
            break
        if not chunk:
            break
        data += chunk
    ss.close()
    if b"HTTP/1.1 200" not in data:
        raise RuntimeError("origin did not return 200: %r" % data[:120])


def proxy_tls_get(proxy, target, mode, sni, path):
    if mode == "socks5":
        conn = connect_proxy_socks5(proxy, target)
    else:
        conn = connect_proxy_http(proxy, target)
    tls_get(conn, sni, path)


def cmd_client(args):
    errors = []

    def one(_index):
        try:
            proxy_tls_get(args.proxy, args.target, args.mode, args.sni, args.path)
        except Exception as exc:  # noqa: BLE001 - report to caller
            errors.append(exc)

    count = max(1, args.concurrency)
    if count == 1:
        one(0)
    else:
        threads = []
        for i in range(count):
            t = threading.Thread(target=one, args=(i,))
            t.start()
            threads.append(t)
        for t in threads:
            t.join()
    if errors:
        sys.stderr.write("client failed: %s\n" % errors[0])
        return 1
    return 0


def cmd_client_http(args):
    phost, pport = parse_hostport(args.proxy)
    target_host, target_port = parse_hostport(args.target)
    url = args.url or ("http://%s:%d/" % (target_host, target_port))
    request = (
        "GET %s HTTP/1.1\r\nHost: %s:%d\r\nConnection: close\r\n\r\n"
        % (url, target_host, target_port)
    ).encode("ascii")
    s = socket.create_connection((phost, pport), timeout=15)
    s.sendall(request)
    data = b""
    while True:
        try:
            chunk = s.recv(65536)
        except (socket.timeout, OSError):
            break
        if not chunk:
            break
        data += chunk
    s.close()
    if b"HTTP/1.1 200" not in data:
        sys.stderr.write("client-http did not get 200: %r\n" % data[:160])
        return 1
    return 0


def cmd_abrupt(args):
    phost, pport = parse_hostport(args.proxy)
    thost, tport = parse_hostport(args.target)
    for _ in range(max(1, args.count)):
        try:
            s = socket.create_connection((phost, pport), timeout=5)
            s.sendall(
                (
                    "CONNECT %s:%d HTTP/1.1\r\nHost: %s:%d\r\n\r\n"
                    % (thost, tport, thost, tport)
                ).encode("ascii")
            )
            resp = b""
            while b"\r\n\r\n" not in resp:
                chunk = s.recv(4096)
                if not chunk:
                    break
                resp += chunk
            s.close()
        except OSError:
            pass
    return 0


def build_parser():
    parser = argparse.ArgumentParser(prog="mock_server.py")
    sub = parser.add_subparsers(dest="command", required=True)

    serve = sub.add_parser("serve")
    serve.add_argument("--port", type=int, default=0)
    serve.add_argument("--certdir", required=True)
    serve.add_argument("--portfile", required=True)
    serve.add_argument("--capture", required=True)
    serve.set_defaults(func=cmd_serve)

    client = sub.add_parser("client")
    client.add_argument("--proxy", required=True)
    client.add_argument("--mode", choices=["http", "socks5"], default="http")
    client.add_argument("--target", required=True)
    client.add_argument("--sni", default="localhost")
    client.add_argument("--path", default="/")
    client.add_argument("--concurrency", type=int, default=1)
    client.set_defaults(func=cmd_client)

    client_http = sub.add_parser("client-http")
    client_http.add_argument("--proxy", required=True)
    client_http.add_argument("--target", required=True)
    client_http.add_argument("--url", default=None)
    client_http.set_defaults(func=cmd_client_http)

    abrupt = sub.add_parser("abrupt")
    abrupt.add_argument("--proxy", required=True)
    abrupt.add_argument("--target", required=True)
    abrupt.add_argument("--count", type=int, default=10)
    abrupt.set_defaults(func=cmd_abrupt)

    return parser


def main(argv):
    parser = build_parser()
    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except KeyboardInterrupt:
        sys.exit(0)
