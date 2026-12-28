#!/bin/sh
# End-to-end tests for tools/call_bridge.py and tools/call_ui/:
# 1. HTTP static UI & /health endpoints
# 2. Two concurrent RFC 6455 WebSocket peers performing full WebRTC call signaling
#    (>64 KiB SDP offer/answer with target_pc_id, ICE object & null, WS ping/pong,
#    abrupt WS disconnect -> PARTICIPANT_LEFT, END_CALL)
# 3. HTTPS/WSS bridge -> TLS TeamFlow server (-C/-K + --tls --ca --cert --key)
set -u

cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/tf-m4-bridge.XXXXXX")
BASE_PORT=$((47100 + $$ % 1000))
P_SRV=$BASE_PORT
P_BRG=$((BASE_PORT + 1))
P_TLS_SRV=$((BASE_PORT + 2))
P_TLS_BRG=$((BASE_PORT + 3))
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

"$ROOT/server/server" -p "$P_SRV" -D "$W/tf.db" -l "$W/server.log" -f "$W/storage" > "$W/server.out" 2>&1 &
PIDS="$PIDS $!"
sleep 0.4

python3 "$ROOT/tools/call_bridge.py" --http-port "$P_BRG" --server-host 127.0.0.1 --server-port "$P_SRV" --quiet > "$W/bridge.out" 2>&1 &
PIDS="$PIDS $!"
sleep 0.4

# TLS server + HTTPS/WSS bridge
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$W/key.pem" -out "$W/cert.pem" \
    -days 1 -subj "/CN=127.0.0.1" -addext "subjectAltName=IP:127.0.0.1" >/dev/null 2>&1

"$ROOT/server/server" -p "$P_TLS_SRV" -D "$W/tf.db" -l "$W/tls_server.log" -f "$W/tls_storage" \
    -C "$W/cert.pem" -K "$W/key.pem" > "$W/tls_server.out" 2>&1 &
PIDS="$PIDS $!"
sleep 0.4

python3 "$ROOT/tools/call_bridge.py" --http-port "$P_TLS_BRG" \
    --cert "$W/cert.pem" --key "$W/key.pem" \
    --server-host 127.0.0.1 --server-port "$P_TLS_SRV" \
    --tls --ca "$W/cert.pem" --quiet > "$W/tls_bridge.out" 2>&1 &
PIDS="$PIDS $!"
sleep 0.4

python3 - "$P_BRG" "$P_TLS_BRG" "$W/cert.pem" <<'PY'
import base64, hashlib, json, os, socket, ssl, struct, sys, time, urllib.request

brg_port, tls_brg_port, cert_path = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

class WsPeer:
    def __init__(self, port, tls_ca=None):
        raw = socket.create_connection(("127.0.0.1", port), timeout=5)
        if tls_ca:
            ctx = ssl.create_default_context(cafile=tls_ca)
            ctx.check_hostname = False
            self.s = ctx.wrap_socket(raw, server_hostname="127.0.0.1")
        else:
            self.s = raw
        key = base64.b64encode(os.urandom(16)).decode()
        req = (
            f"GET /ws HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\n"
            f"Upgrade: websocket\r\nConnection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n"
        ).encode()
        self.s.sendall(req)
        resp = b""
        while b"\r\n\r\n" not in resp:
            resp += self.s.recv(4096)
        head = resp.split(b"\r\n\r\n", 1)[0].decode()
        expected = base64.b64encode(hashlib.sha1((key + WS_GUID).encode()).digest()).decode()
        assert "101 Switching Protocols" in head and expected in head, f"bad WS upgrade: {head}"
        self.buf = bytearray(resp.split(b"\r\n\r\n", 1)[1])
        self.nid = 1
        self.events = []

    def _read_exact(self, n, timeout=5.0):
        self.s.settimeout(timeout)
        while len(self.buf) < n:
            ch = self.s.recv(65536)
            assert ch, "WS EOF"
            self.buf.extend(ch)
        out = bytes(self.buf[:n])
        del self.buf[:n]
        return out

    def send_frame(self, opcode, payload):
        mask = os.urandom(4)
        n = len(payload)
        b0 = 0x80 | opcode
        if n < 126:
            hdr = struct.pack("!BB", b0, 0x80 | n)
        elif n < 65536:
            hdr = struct.pack("!BBH", b0, 0x80 | 126, n)
        else:
            hdr = struct.pack("!BBQ", b0, 0x80 | 127, n)
        masked = bytes(payload[i] ^ mask[i & 3] for i in range(n))
        self.s.sendall(hdr + mask + masked)

    def recv_frame(self, timeout=5.0):
        h = self._read_exact(2, timeout)
        opcode = h[0] & 0x0F
        length = h[1] & 0x7F
        if length == 126:
            length = struct.unpack("!H", self._read_exact(2, timeout))[0]
        elif length == 127:
            length = struct.unpack("!Q", self._read_exact(8, timeout))[0]
        payload = self._read_exact(length, timeout) if length > 0 else b""
        return opcode, payload

    def rpc(self, typ, data):
        rid = self.nid; self.nid += 1
        body = json.dumps({"kind": "REQ", "id": rid, "type": typ, "data": data}, separators=(",", ":")).encode()
        self.send_frame(0x1, body)
        while True:
            op, payload = self.recv_frame()
            if op != 0x1:
                continue
            m = json.loads(payload.decode())
            if m.get("kind") == "EVENT":
                self.events.append(m)
            elif m.get("kind") == "RES" and m.get("id") == rid:
                return m

    def wait_event(self, ev_type, timeout=3.0):
        for i, e in enumerate(self.events):
            if e.get("type") == ev_type:
                return self.events.pop(i)
        end = time.time() + timeout
        while time.time() < end:
            try:
                op, payload = self.recv_frame(max(0.05, end - time.time()))
            except socket.timeout:
                break
            if op != 0x1:
                continue
            m = json.loads(payload.decode())
            if m.get("kind") == "EVENT":
                if m.get("type") == ev_type:
                    return m
                self.events.append(m)
        return None

    def close(self):
        self.s.close()

results = []
def ok(name, cond):
    results.append((name, bool(cond)))

# 1. HTTP static UI and /health checks
with urllib.request.urlopen(f"http://127.0.0.1:{brg_port}/") as r:
    html = r.read().decode()
    ok("HTTP GET / serves TeamFlow WebRTC call UI", r.status == 200 and "TeamFlow WebRTC Call Client" in html)
with urllib.request.urlopen(f"http://127.0.0.1:{brg_port}/app.js") as r:
    js = r.read().decode()
    ok("HTTP GET /app.js serves WebRTC mesh client script", r.status == 200 and "RTCPeerConnection" in js)
with urllib.request.urlopen(f"http://127.0.0.1:{brg_port}/health") as r:
    h = json.loads(r.read().decode())
    ok("HTTP GET /health reports bridge status OK", r.status == 200 and h["status"] == "ok" and h["tls"] is False)

# 2. Two WebSocket peers run full WebRTC signaling through bridge -> TeamFlow server
alice = WsPeer(brg_port)
bob = WsPeer(brg_port)

assert alice.rpc("REGISTER", {"username": "alice", "password": "alicepass1"})["status"] == "OK"
assert bob.rpc("REGISTER", {"username": "bob", "password": "bobpass12"})["status"] == "OK"
assert alice.rpc("LOGIN", {"username": "alice", "password": "alicepass1"})["status"] == "OK"
assert bob.rpc("LOGIN", {"username": "bob", "password": "bobpass12"})["status"] == "OK"
assert alice.rpc("CREATE_PROJECT", {"name": "Video Proj", "operation_id": "e0000000-0000-4000-8000-000000000001"})["status"] == "OK"
assert alice.rpc("INVITE_MEMBER", {"project_id": 1, "user_id": 2, "operation_id": "e0000000-0000-4000-8000-000000000002"})["status"] == "OK"
assert bob.rpc("RESPOND_INVITE", {"invitation_id": 1, "accept": True, "operation_id": "e0000000-0000-4000-8000-000000000003"})["status"] == "OK"
assert alice.wait_event("MEMBER_JOINED") is not None

# WebSocket Ping -> Pong
alice.send_frame(0x9, b"hb")
pong_op, pong_body = alice.recv_frame()
ok("WebSocket Ping receives Pong frame", pong_op == 0xA and pong_body == b"hb")

rc = alice.rpc("CREATE_CALL", {"project_id": 1, "operation_id": "e0000000-0000-4000-8000-000000000004"})
cid, alice_pc = rc["data"]["call_id"], rc["data"]["pc_id"]
ev_start = bob.wait_event("CALL_STARTED")
ok("bridge WS: CREATE_CALL pushes CALL_STARTED to Bob", rc["status"] == "OK" and ev_start is not None and ev_start["data"]["call_id"] == cid)

rj = bob.rpc("JOIN_CALL", {"call_id": cid})
bob_pc = rj["data"]["pc_id"]
ev_join = alice.wait_event("PARTICIPANT_JOINED")
ok("bridge WS: JOIN_CALL returns participants + pushes PARTICIPANT_JOINED",
   rj["status"] == "OK" and len(rj["data"]["participants"]) == 2 and ev_join is not None and ev_join["data"]["pc_id"] == bob_pc)

# Large (>64 KiB) SDP offer with target_pc_id over RFC 6455 extended length frame
big_sdp = "v=0\r\no=- 1 2 IN IP4 127.0.0.1\r\ns=BridgeTest\r\n" + ("a=ext:" + "z" * 80 + "\r\n") * 950
assert len(big_sdp) > 65536
ro = bob.rpc("RTC_DESCRIPTION", {
    "call_id": cid, "pc_id": bob_pc, "target_pc_id": alice_pc, "negotiation_id": "neg-ws-1",
    "description": {"type": "offer", "sdp": big_sdp}
})
ev_o = alice.wait_event("RTC_DESCRIPTION")
ok("bridge WS: >64 KiB SDP offer routed via target_pc_id to Alice",
   ro["status"] == "OK" and ev_o is not None and ev_o["data"]["description"]["sdp"] == big_sdp)

ra = alice.rpc("RTC_DESCRIPTION", {
    "call_id": cid, "pc_id": alice_pc, "target_pc_id": bob_pc, "negotiation_id": "neg-ws-1",
    "description": {"type": "answer", "sdp": "v=0\r\ns=BridgeAnswer\r\n"}
})
ev_a = bob.wait_event("RTC_DESCRIPTION")
ok("bridge WS: SDP answer routed back to Bob",
   ra["status"] == "OK" and ev_a is not None and ev_a["data"]["description"]["type"] == "answer")

ri1 = bob.rpc("ICE_CANDIDATE", {
    "call_id": cid, "pc_id": bob_pc, "target_pc_id": alice_pc, "negotiation_id": "neg-ws-1",
    "candidate": {"candidate": "candidate:1 1 UDP 2122252543 127.0.0.1 54321 typ host", "sdpMid": "0", "sdpMLineIndex": 0}
})
ev_i1 = alice.wait_event("ICE_CANDIDATE")
ri2 = bob.rpc("ICE_CANDIDATE", {
    "call_id": cid, "pc_id": bob_pc, "target_pc_id": alice_pc, "negotiation_id": "neg-ws-1", "candidate": None
})
ev_i2 = alice.wait_event("ICE_CANDIDATE")
ok("bridge WS: ICE candidate + null end-of-candidates relayed",
   ri1["status"] == "OK" and ri2["status"] == "OK"
   and ev_i1 is not None and "54321" in ev_i1["data"]["candidate"]["candidate"]
   and ev_i2 is not None and ev_i2["data"]["candidate"] is None)

# Abrupt browser tab close -> bridge closes TCP -> server pushes PARTICIPANT_LEFT
bob.close()
ev_left = alice.wait_event("PARTICIPANT_LEFT")
ok("bridge WS: abrupt browser disconnect triggers PARTICIPANT_LEFT",
   ev_left is not None and ev_left["data"]["pc_id"] == bob_pc)

re = alice.rpc("END_CALL", {"call_id": cid})
ok("bridge WS: END_CALL succeeds", re["status"] == "OK")
alice.close()

# 3. HTTPS/WSS bridge -> TLS TeamFlow server
ctx = ssl.create_default_context(cafile=cert_path)
ctx.check_hostname = False
with urllib.request.urlopen(f"https://127.0.0.1:{tls_brg_port}/health", context=ctx) as r:
    th = json.loads(r.read().decode())
    ok("HTTPS/WSS bridge /health reports tls=true", r.status == 200 and th["tls"] is True)

tls_peer = WsPeer(tls_brg_port, tls_ca=cert_path)
rp = tls_peer.rpc("PING", {})
rl = tls_peer.rpc("LOGIN", {"username": "alice", "password": "alicepass1"})
rc2 = tls_peer.rpc("CREATE_CALL", {"project_id": 1, "operation_id": "e0000000-0000-4000-8000-000000000005"})
re2 = tls_peer.rpc("END_CALL", {"call_id": rc2["data"]["call_id"]}) if rc2["status"] == "OK" else {}
tls_peer.close()
ok("WSS bridge -> TLS TeamFlow server: PING, LOGIN, CREATE_CALL, END_CALL succeed",
   rp["status"] == "OK" and rl["status"] == "OK" and rc2["status"] == "OK" and re2.get("status") == "OK")

bad = False
for name, passed in results:
    print(("PASS " if passed else "FAIL ") + name)
    if not passed:
        bad = True
print("ALL PASS" if not bad else "FAILED")
sys.exit(1 if bad else 0)
PY
exit $?
