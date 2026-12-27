#!/bin/sh
# End-to-end tests for M4 TLS transport on main AND file sockets:
# - openssl s_client certificate verification
# - TLS client workflow (auth, project, task, chat, 1 MiB file upload + download)
#   through a raw TCP wire-capture proxy (0 plaintext leaked)
# - untrusted CA rejection & --insecure
# - pipelined multi-frame record in a single TLS record (SSL_pending() handling)
set -u

cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/tf-m4-tls.XXXXXX")
BASE_PORT=$((44100 + $$ % 1000))
P_TLS=$BASE_PORT
P_PROXY=$((BASE_PORT + 1))
PIDS=""
fail=0

cleanup() {
    for p in $PIDS; do
        kill "$p" 2>/dev/null || true
    done
    for p in $PIDS; do
        wait "$p" 2>/dev/null || true
    done
    rm -rf "$W"
}
trap cleanup EXIT

pass() { echo "PASS $1"; }
bad() { echo "FAIL $1"; fail=1; }
check() { d=$1; shift; if "$@"; then pass "$d"; else bad "$d"; fi; }
sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        shasum -a 256 "$1" | awk '{print $1}'
    fi
}

openssl req -x509 -newkey rsa:2048 -nodes -keyout "$W/key.pem" -out "$W/cert.pem" \
    -days 1 -subj "/CN=127.0.0.1" -addext "subjectAltName=IP:127.0.0.1" >/dev/null 2>&1
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$W/other.key" -out "$W/other.pem" \
    -days 1 -subj "/CN=other" >/dev/null 2>&1

"$ROOT/server/server" -p "$P_TLS" -D "$W/tls.db" -l "$W/tls.log" -f "$W/tls_storage" \
    -C "$W/cert.pem" -K "$W/key.pem" > "$W/tls.out" 2>&1 &
PIDS="$PIDS $!"
sleep 0.4

check "openssl s_client connects and verifies TLS server cert" sh -c "
    printf '' | openssl s_client -connect 127.0.0.1:$P_TLS -CAfile '$W/cert.pem' 2>&1 | grep -qF 'Verify return code: 0 (ok)'"

# Raw TCP wire-capture proxy in front of TLS server proves zero plaintext travels on the wire.
python3 - "$P_PROXY" "$P_TLS" "$W/wire.bin" <<'PY' &
import socket, sys, threading

listen_p, target_p, cap_path = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
lock = threading.Lock()
srv = socket.socket()
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", listen_p))
srv.listen(16)

def pipe(src, dst):
    try:
        while True:
            d = src.recv(65536)
            if not d: break
            with lock:
                with open(cap_path, "ab") as f: f.write(d)
            dst.sendall(d)
    except Exception:
        pass
    finally:
        try: dst.shutdown(socket.SHUT_WR)
        except Exception: pass

def handle(c):
    s = socket.create_connection(("127.0.0.1", target_p))
    t1 = threading.Thread(target=pipe, args=(c, s), daemon=True)
    t2 = threading.Thread(target=pipe, args=(s, c), daemon=True)
    t1.start(); t2.start()

while True:
    c, _ = srv.accept()
    threading.Thread(target=handle, args=(c,), daemon=True).start()
PY
PIDS="$PIDS $!"
sleep 0.3

dd if=/dev/urandom of="$W/tls_1mb.bin" bs=1048576 count=1 2>/dev/null
TLS_SHA=$(sha256_of "$W/tls_1mb.bin")

(
    echo "register alice alicepass1"
    sleep 0.2
    echo "login alice alicepass1"
    sleep 0.2
    echo "newproject TLS Project"
    sleep 0.2
    echo "newtask 1 2026-12-01 2026-12-10 - Encrypted task"
    sleep 0.2
    echo "chat 1 secret-tls-plaintext-check"
    sleep 0.2
    echo "upload 1 $W/tls_1mb.bin"
    sleep 1.8
    echo "download 1 $W/tls_1mb_down.bin"
    sleep 1.8
    echo "quit"
) | "$ROOT/client/client" --tls --ca "$W/cert.pem" 127.0.0.1 "$P_PROXY" > "$W/cli_tls.out" 2>&1

TLS_DOWN_SHA=$(sha256_of "$W/tls_1mb_down.bin" 2>/dev/null)
check "TLS client: auth, project, task, chat, 1 MiB file upload+download over TLS file socket" sh -c "
    grep -qF 'Connected to 127.0.0.1:$P_PROXY (TLS)' '$W/cli_tls.out' &&
    grep -qF 'UPLOAD COMPLETE' '$W/cli_tls.out' &&
    grep -qF 'DOWNLOAD COMPLETE' '$W/cli_tls.out' &&
    [ '$TLS_DOWN_SHA' = '$TLS_SHA' ] &&
    cmp -s '$W/tls_1mb.bin' '$W/tls_1mb_down.bin'"

check "TLS wire capture contains no plaintext JSON, credentials, or chat text" python3 - "$W/wire.bin" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
assert len(data) > 100000, f"too few wire bytes: {len(data)}"
assert b"\x16\x03" in data, "missing TLS handshake record header"
for secret in (b"secret-tls-plaintext-check", b"alicepass1", b'"kind":"REQ"', b"UPLOAD_FILE"):
    assert secret not in data, f"plaintext leaked on wire: {secret!r}"
PY

check "TLS rejects untrusted certificate when --ca does not match" sh -c "
    ! printf 'quit\n' | '$ROOT/client/client' --tls --ca '$W/other.pem' 127.0.0.1 '$P_TLS' >/dev/null 2>&1"

check "TLS client --insecure connects to self-signed cert" sh -c "
    printf 'ping\nquit\n' | '$ROOT/client/client' --insecure 127.0.0.1 '$P_TLS' | grep -qF 'PING #1 OK'"

check "TLS server handles pipelined multi-frame record (SSL_pending check)" python3 - "$P_TLS" "$W/cert.pem" <<'PY'
import json, socket, ssl, struct, sys

ctx = ssl.create_default_context(cafile=sys.argv[2])
ctx.check_hostname = False
raw = socket.create_connection(("127.0.0.1", int(sys.argv[1])), timeout=5)
s = ctx.wrap_socket(raw)
wire = b""
for i in range(1, 6):
    b = json.dumps({"kind": "REQ", "id": i, "type": "PING", "data": {}}, separators=(",", ":")).encode()
    wire += struct.pack("!I", len(b)) + b
s.sendall(wire)

buf = b""
ids = []
while len(ids) < 5:
    while len(buf) < 4:
        buf += s.recv(65536)
    n = struct.unpack("!I", buf[:4])[0]
    while len(buf) < 4 + n:
        buf += s.recv(65536)
    m = json.loads(buf[4:4+n].decode())
    buf = buf[4+n:]
    assert m["status"] == "OK"
    ids.append(m["id"])
s.close()
assert ids == [1, 2, 3, 4, 5], f"unexpected ids: {ids}"
PY

[ $fail -eq 0 ] && echo "ALL PASS" || echo "FAILED"
exit $fail
