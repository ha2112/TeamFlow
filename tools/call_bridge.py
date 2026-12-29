#!/usr/bin/env python3
"""TeamFlow Web & WebRTC browser bridge: serves the React web client (web/dist,
falling back to tools/call_ui) and proxies RFC 6455 WebSocket frames <-> TeamFlow
4-byte length-prefixed JSON TCP/TLS frames unaltered.

Each browser WebSocket connection opens its own dedicated TCP/TLS socket to the
TeamFlow server, so the web client uses separate TCP/TLS sockets for the main
session and for file uploads/downloads.

Standard library only (Python 3.8+, no pip packages required).
"""

import argparse
import base64
import datetime
import hashlib
import json
import mimetypes
import os
import socket
import ssl
import struct
import sys
import threading

WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
TF_FRAME_HARD_MAX = 256 * 1024

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(TOOLS_DIR)
DEFAULT_WEB_DIST = os.path.join(REPO_ROOT, "web", "dist")
LEGACY_CALL_UI = os.path.join(TOOLS_DIR, "call_ui")

EXTRA_MIME = {
    ".html": "text/html; charset=utf-8",
    ".js": "application/javascript; charset=utf-8",
    ".mjs": "application/javascript; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".json": "application/json; charset=utf-8",
    ".svg": "image/svg+xml",
    ".png": "image/png",
    ".jpg": "image/jpeg",
    ".jpeg": "image/jpeg",
    ".ico": "image/x-icon",
    ".woff": "font/woff",
    ".woff2": "font/woff2",
    ".map": "application/json; charset=utf-8",
}

_conn_seq = 0
_conn_seq_lock = threading.Lock()
_log_lock = threading.Lock()


def next_conn_id():
    global _conn_seq
    with _conn_seq_lock:
        _conn_seq += 1
        return _conn_seq


def utc_stamp():
    now = datetime.datetime.now(datetime.timezone.utc)
    return now.strftime("%Y-%m-%dT%H:%M:%S.") + f"{now.microsecond // 1000:03d}Z"


def redact_password(text):
    if '"password"' not in text:
        return text
    try:
        obj = json.loads(text)
        data = obj.get("data")
        if isinstance(data, dict) and "password" in data:
            data["password"] = "***"
            return json.dumps(obj, separators=(",", ":"), ensure_ascii=False)
    except Exception:
        pass
    return text


class BridgeLogger:
    """Matches TeamFlow M1/M2 console ([SEND]/[RECV]) and log-file (UTC + redacted password) format."""

    def __init__(self, verbose=True, log_path=None):
        self.verbose = verbose
        self.fp = open(log_path, "a", encoding="utf-8") if log_path else None

    def info(self, msg):
        with _log_lock:
            if self.verbose:
                print(f"[INFO] {msg}", flush=True)
            if self.fp:
                self.fp.write(f"{utc_stamp()} {msg}\n")
                self.fp.flush()

    def frame(self, direction, conn_id, raw_bytes):
        text = raw_bytes.decode("utf-8", errors="replace")
        wire_len = len(raw_bytes)
        with _log_lock:
            if self.verbose:
                # Console prints exact unaltered wire JSON (M1/M2 convention).
                print(f"[{direction} conn#{conn_id} len={wire_len}] {text}", flush=True)
            if self.fp:
                # Log file keeps true wire len= and redacts data.password (server/log.c convention).
                self.fp.write(f"{utc_stamp()} {direction} conn#{conn_id} len={wire_len} {redact_password(text)}\n")
                self.fp.flush()

    def close(self):
        with _log_lock:
            if self.fp:
                self.fp.close()
                self.fp = None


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


def send_http_response(sock, status, content_type, body, cache_control="no-store"):
    if isinstance(body, str):
        body = body.encode("utf-8")
    resp = (
        f"HTTP/1.1 {status}\r\n"
        f"Content-Type: {content_type}\r\n"
        f"Content-Length: {len(body)}\r\n"
        f"Cache-Control: {cache_control}\r\n"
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


def content_type_for(path):
    _, ext = os.path.splitext(path.lower())
    if ext in EXTRA_MIME:
        return EXTRA_MIME[ext]
    guess, _ = mimetypes.guess_type(path)
    return guess or "application/octet-stream"


def resolve_static_file(ui_dir, req_path):
    rel = req_path.lstrip("/")
    if not rel:
        rel = "index.html"
    root = os.path.realpath(ui_dir)
    candidate = os.path.realpath(os.path.join(root, rel))
    if candidate != root and not candidate.startswith(root + os.sep):
        return None
    if os.path.isfile(candidate):
        return candidate
    # SPA client-side route fallback when path has no file extension.
    if "." not in os.path.basename(rel):
        idx = os.path.join(root, "index.html")
        if os.path.isfile(idx):
            return idx
    return None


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

    conn_id = next_conn_id()
    logger = cfg["logger"]
    ws_lock = threading.Lock()
    stop = threading.Event()
    logger.info(
        f"conn#{conn_id} {peer_label} connected -> {cfg['server_host']}:{cfg['server_port']}"
        f"{' (TLS)' if cfg['use_tls'] else ''}"
    )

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
                logger.frame("RECV", conn_id, body)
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
            logger.frame("SEND", conn_id, msg)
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
        logger.info(f"conn#{conn_id} {peer_label} closed")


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
                "ui": os.path.basename(os.path.realpath(cfg["ui_dir"])),
            })
            send_http_response(conn, "200 OK", "application/json", payload)
            return

        full_path = resolve_static_file(cfg["ui_dir"], path)
        if full_path is None:
            send_http_response(conn, "404 Not Found", "text/plain", "Not Found")
            return

        cache = "public, max-age=31536000, immutable" if "/assets/" in path else "no-store"
        with open(full_path, "rb") as f:
            send_http_response(conn, "200 OK", content_type_for(full_path), f.read(), cache_control=cache)
    except OSError:
        pass
    finally:
        try:
            conn.close()
        except OSError:
            pass


def serve_conn(conn, addr, cfg, https_ctx):
    # TLS handshake runs here, not in the accept loop, so one bad client cannot block the others.
    if https_ctx:
        try:
            conn.settimeout(10.0)
            conn = https_ctx.wrap_socket(conn, server_side=True)
        except OSError:  # includes ssl.SSLError
            conn.close()
            return
    handle_client(conn, addr, cfg)


def default_ui_dir():
    if os.path.isfile(os.path.join(DEFAULT_WEB_DIST, "index.html")):
        return DEFAULT_WEB_DIST
    return LEGACY_CALL_UI


def main():
    p = argparse.ArgumentParser(description="TeamFlow Web & WebRTC browser bridge (HTTP/WS <-> TeamFlow TCP/TLS)")
    p.add_argument("--listen", default="127.0.0.1", help="HTTP/WS bind address (default 127.0.0.1)")
    p.add_argument("--http-port", type=int, default=8080, help="HTTP/WS listen port (default 8080)")
    p.add_argument("--server-host", default="127.0.0.1", help="TeamFlow server host (default 127.0.0.1)")
    p.add_argument("--server-port", type=int, default=3000, help="TeamFlow server port (default 3000)")
    p.add_argument("--ui-dir", default=None, help="Static UI directory (default: web/dist if built, else tools/call_ui)")
    p.add_argument("--tls", action="store_true", help="Connect to TeamFlow server using TLS")
    p.add_argument("--ca", dest="ca_path", default=None, help="CA certificate PEM for verifying TeamFlow TLS server")
    p.add_argument("--insecure", action="store_true", help="Skip TLS cert verification for TeamFlow server")
    p.add_argument("--cert", default=None, help="Serve browser UI over HTTPS/WSS using this cert PEM")
    p.add_argument("--key", default=None, help="Private key PEM for HTTPS/WSS browser UI")
    p.add_argument("--log-file", default=None, help="Optional bridge log file (UTC timestamps, redacted passwords)")
    p.add_argument("--quiet", action="store_true", help="Suppress per-frame bridge console logs")
    args = p.parse_args()

    if bool(args.cert) != bool(args.key):
        p.error("--cert and --key must be provided together")

    ui_dir = args.ui_dir or default_ui_dir()
    if not os.path.isdir(ui_dir):
        p.error(f"UI directory does not exist: {ui_dir}")

    use_tls = args.tls or bool(args.ca_path) or args.insecure
    logger = BridgeLogger(verbose=not args.quiet, log_path=args.log_file)
    cfg = {
        "server_host": args.server_host,
        "server_port": args.server_port,
        "ui_dir": ui_dir,
        "use_tls": use_tls,
        "ca_path": args.ca_path,
        "insecure": args.insecure,
        "logger": logger,
    }

    https_ctx = None
    if args.cert and args.key:
        https_ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        https_ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        https_ctx.load_cert_chain(certfile=args.cert, keyfile=args.key)

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((args.listen, args.http_port))
    srv.listen(64)

    scheme = "https" if https_ctx else "http"
    print(
        f"[INFO] TeamFlow bridge listening on {scheme}://{args.listen}:{args.http_port} "
        f"-> {args.server_host}:{args.server_port}{' (TLS)' if use_tls else ''} (ui={ui_dir})",
        flush=True,
    )

    try:
        while True:
            raw_conn, addr = srv.accept()
            t = threading.Thread(target=serve_conn, args=(raw_conn, addr, cfg, https_ctx), daemon=True)
            t.start()
    except KeyboardInterrupt:
        pass
    finally:
        srv.close()
        logger.close()


if __name__ == "__main__":
    main()
