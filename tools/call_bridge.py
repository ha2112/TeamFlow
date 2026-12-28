#!/usr/bin/env python3
"""TeamFlow WebRTC browser bridge: serves tools/call_ui and proxies RFC 6455 WebSocket
frames <-> TeamFlow 4-byte length-prefixed JSON TCP/TLS frames unaltered.

Standard library only (Python 3.8+, no pip packages required).
"""

import argparse
import base64
import hashlib
import json
import os
import socket
import ssl
import struct
import sys
import threading

WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
TF_FRAME_HARD_MAX = 256 * 1024

UI_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "call_ui")
STATIC_TYPES = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/index.html": ("index.html", "text/html; charset=utf-8"),
    "/style.css": ("style.css", "text/css; charset=utf-8"),
    "/app.js": ("app.js", "application/javascript; charset=utf-8"),
}


def recv_exact(sock, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            return None
        buf.extend(chunk)
    return bytes(buf)


def ws_send(sock, lock, opcode, payload):
    length = len(payload)
    first = 0x80 | (opcode & 0x0F)
    if length < 126:
        header = struct.pack("!BB", first, length)
    elif length < 65536:
        header = struct.pack("!BBH", first, 126, length)
    else:
        header = struct.pack("!BBQ", first, 127, length)
    with lock:
        sock.sendall(header + payload)


def ws_recv_message(sock, ws_lock):
    """Reads one complete WebSocket text/binary message (handling fragmentation and ping)."""
    chunks = []
    msg_opcode = None
    total = 0
    while True:
        hdr = recv_exact(sock, 2)
        if hdr is None:
            return None
        b0, b1 = hdr[0], hdr[1]
        fin = (b0 & 0x80) != 0
        opcode = b0 & 0x0F
        masked = (b1 & 0x80) != 0
        length = b1 & 0x7F
        if length == 126:
            ext = recv_exact(sock, 2)
            if ext is None:
                return None
            length = struct.unpack("!H", ext)[0]
        elif length == 127:
            ext = recv_exact(sock, 8)
            if ext is None:
                return None
            length = struct.unpack("!Q", ext)[0]

        if length > TF_FRAME_HARD_MAX:
            return None

        mask_key = recv_exact(sock, 4) if masked else None
        if masked and mask_key is None:
            return None

        payload = recv_exact(sock, length) if length > 0 else b""
        if payload is None:
            return None
        if masked and length > 0:
            payload = bytes(payload[i] ^ mask_key[i & 3] for i in range(length))

        if opcode == 0x8:  # Close
            try:
                ws_send(sock, ws_lock, 0x8, b"")
            except OSError:
                pass
            return None
        if opcode == 0x9:  # Ping -> Pong
            ws_send(sock, ws_lock, 0xA, payload)
            continue
        if opcode == 0xA:  # Pong
            continue

        if opcode in (0x1, 0x2):
            msg_opcode = opcode
            chunks = [payload]
            total = len(payload)
        elif opcode == 0x0 and msg_opcode is not None:
            total += len(payload)
            if total > TF_FRAME_HARD_MAX:
                return None
            chunks.append(payload)
        else:
            return None

        if fin:
            return b"".join(chunks)


def connect_teamflow(cfg):
    raw = socket.create_connection((cfg["server_host"], cfg["server_port"]), timeout=10)
    raw.settimeout(None)
    if cfg["use_tls"]:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        if cfg["insecure"]:
            ctx.check_hostname = False
            ctx.verify_mode = ssl.CERT_NONE
        else:
            ctx.check_hostname = False
            if cfg["ca_path"]:
                ctx.load_verify_locations(cafile=cfg["ca_path"])
            else:
                ctx.load_default_certs()
        return ctx.wrap_socket(raw, server_hostname=cfg["server_host"])
    return raw


def send_http_response(sock, status, content_type, body):
    if isinstance(body, str):
        body = body.encode("utf-8")
    resp = (
        f"HTTP/1.1 {status}\r\n"
        f"Content-Type: {content_type}\r\n"
        f"Content-Length: {len(body)}\r\n"
        f"Cache-Control: no-store\r\n"
        f"Connection: close\r\n\r\n"
    ).encode("ascii") + body
    sock.sendall(resp)


def read_http_request(sock):
    data = bytearray()
    while b"\r\n\r\n" not in data:
        chunk = sock.recv(4096)
        if not chunk:
            return None, None, {}
        data.extend(chunk)
        if len(data) > 16384:
            return None, None, {}
    head = bytes(data.split(b"\r\n\r\n", 1)[0]).decode("iso-8859-1", errors="replace")
    lines = head.split("\r\n")
    if not lines:
        return None, None, {}
    parts = lines[0].split(" ")
    if len(parts) < 2:
        return None, None, {}
    method = parts[0].upper()
    path = parts[1].split("?", 1)[0]
    headers = {}
    for line in lines[1:]:
        if ":" in line:
            k, v = line.split(":", 1)
            headers[k.strip().lower()] = v.strip()
    return method, path, headers


def bridge_websocket(ws_sock, headers, peer_label, cfg):
    ws_key = headers.get("sec-websocket-key")
    if not ws_key:
        send_http_response(ws_sock, "400 Bad Request", "text/plain", "Missing Sec-WebSocket-Key")
        return

    try:
        tf_sock = connect_teamflow(cfg)
    except Exception as exc:
        send_http_response(ws_sock, "502 Bad Gateway", "text/plain", f"Cannot connect to TeamFlow server: {exc}")
        return

    accept_val = base64.b64encode(hashlib.sha1((ws_key + WS_GUID).encode("ascii")).digest()).decode("ascii")
    handshake = (
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        f"Sec-WebSocket-Accept: {accept_val}\r\n\r\n"
    ).encode("ascii")
    ws_sock.sendall(handshake)

    ws_lock = threading.Lock()
    stop = threading.Event()
    if cfg["verbose"]:
        print(f"[BRIDGE] {peer_label} connected -> {cfg['server_host']}:{cfg['server_port']}", flush=True)

    def tf_to_ws():
        try:
            while not stop.is_set():
                hdr = recv_exact(tf_sock, 4)
                if hdr is None:
                    break
                n = struct.unpack("!I", hdr)[0]
                if n == 0 or n > TF_FRAME_HARD_MAX:
                    break
                body = recv_exact(tf_sock, n)
                if body is None:
                    break
                if cfg["verbose"]:
                    print(f"[BRIDGE RECV {peer_label} len={n}] {body.decode('utf-8', errors='replace')}", flush=True)
                ws_send(ws_sock, ws_lock, 0x1, body)
        except OSError:
            pass
        finally:
            stop.set()
            try:
                ws_sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    reader = threading.Thread(target=tf_to_ws, daemon=True)
    reader.start()

    try:
        while not stop.is_set():
            msg = ws_recv_message(ws_sock, ws_lock)
            if msg is None:
                break
            if len(msg) == 0 or len(msg) > TF_FRAME_HARD_MAX:
                break
            if cfg["verbose"]:
                print(f"[BRIDGE SEND {peer_label} len={len(msg)}] {msg.decode('utf-8', errors='replace')}", flush=True)
            tf_sock.sendall(struct.pack("!I", len(msg)) + msg)
    except OSError:
        pass
    finally:
        stop.set()
        try:
            tf_sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            tf_sock.close()
        except OSError:
            pass
        reader.join(timeout=2.0)
        if cfg["verbose"]:
            print(f"[BRIDGE] {peer_label} disconnected", flush=True)


def handle_client(conn, addr, cfg):
    peer_label = f"{addr[0]}:{addr[1]}"
    try:
        conn.settimeout(10.0)
        method, path, headers = read_http_request(conn)
        conn.settimeout(None)
        if method is None:
            return

        if path == "/ws" and headers.get("upgrade", "").lower() == "websocket":
            bridge_websocket(conn, headers, peer_label, cfg)
            return

        if method != "GET":
            send_http_response(conn, "405 Method Not Allowed", "text/plain", "Method Not Allowed")
            return

        if path == "/health":
            payload = json.dumps({
                "status": "ok",
                "server": f"{cfg['server_host']}:{cfg['server_port']}",
                "tls": cfg["use_tls"],
            })
            send_http_response(conn, "200 OK", "application/json", payload)
            return

        if path in STATIC_TYPES:
            filename, ctype = STATIC_TYPES[path]
            full_path = os.path.join(UI_DIR, filename)
            if not os.path.isfile(full_path):
                send_http_response(conn, "404 Not Found", "text/plain", f"Missing UI file: {filename}")
                return
            with open(full_path, "rb") as f:
                send_http_response(conn, "200 OK", ctype, f.read())
            return

        send_http_response(conn, "404 Not Found", "text/plain", "Not Found")
    except OSError:
        pass
    finally:
        try:
            conn.close()
        except OSError:
            pass


def main():
    p = argparse.ArgumentParser(description="TeamFlow WebRTC browser bridge (HTTP/WS <-> TeamFlow TCP/TLS)")
    p.add_argument("--listen", default="127.0.0.1", help="HTTP/WS bind address (default 127.0.0.1)")
    p.add_argument("--http-port", type=int, default=8080, help="HTTP/WS listen port (default 8080)")
    p.add_argument("--server-host", default="127.0.0.1", help="TeamFlow server host (default 127.0.0.1)")
    p.add_argument("--server-port", type=int, default=3000, help="TeamFlow server port (default 3000)")
    p.add_argument("--tls", action="store_true", help="Connect to TeamFlow server using TLS")
    p.add_argument("--ca", dest="ca_path", default=None, help="CA certificate PEM for verifying TeamFlow TLS server")
    p.add_argument("--insecure", action="store_true", help="Skip TLS cert verification for TeamFlow server")
    p.add_argument("--cert", default=None, help="Serve browser UI over HTTPS/WSS using this cert PEM")
    p.add_argument("--key", default=None, help="Private key PEM for HTTPS/WSS browser UI")
    p.add_argument("--quiet", action="store_true", help="Suppress per-frame bridge logs")
    args = p.parse_args()

    if bool(args.cert) != bool(args.key):
        p.error("--cert and --key must be provided together")

    use_tls = args.tls or bool(args.ca_path) or args.insecure
    cfg = {
        "server_host": args.server_host,
        "server_port": args.server_port,
        "use_tls": use_tls,
        "ca_path": args.ca_path,
        "insecure": args.insecure,
        "verbose": not args.quiet,
    }

    https_ctx = None
    if args.cert and args.key:
        https_ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        https_ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        https_ctx.load_cert_chain(certfile=args.cert, keyfile=args.key)

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((args.listen, args.http_port))
    srv.listen(32)

    scheme = "https" if https_ctx else "http"
    print(
        f"[INFO] TeamFlow WebRTC call bridge listening on {scheme}://{args.listen}:{args.http_port} "
        f"-> {args.server_host}:{args.server_port}{' (TLS)' if use_tls else ''}",
        flush=True,
    )

    try:
        while True:
            raw_conn, addr = srv.accept()
            if https_ctx:
                try:
                    conn = https_ctx.wrap_socket(raw_conn, server_side=True)
                except ssl.SSLError:
                    raw_conn.close()
                    continue
            else:
                conn = raw_conn
            t = threading.Thread(target=handle_client, args=(conn, addr, cfg), daemon=True)
            t.start()
    except KeyboardInterrupt:
        pass
    finally:
        srv.close()


if __name__ == "__main__":
    main()
