#!/bin/sh
# End-to-end tests for tools/call_bridge.py, React web UI (web/dist) / tools/call_ui/:
# 1. HTTP static UI (React SPA bundle + assets + SPA route fallback, or call_ui fallback) & /health
# 2. Bridge M1/M2 log file (UTC timestamps + redacted passwords)
# 3. Separate-socket file upload + GET_TASK files[] + separate-socket file download via WS
# 4. Two concurrent RFC 6455 WebSocket peers performing full WebRTC call signaling
#    (>64 KiB SDP offer/answer with target_pc_id, ICE object & null, WS ping/pong,
#    abrupt WS disconnect -> PARTICIPANT_LEFT, END_CALL)
# 5. HTTPS/WSS bridge -> TLS TeamFlow server (-C/-K + --tls --ca --cert --key)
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

python3 "$ROOT/tools/call_bridge.py" --http-port "$P_BRG" --server-host 127.0.0.1 --server-port "$P_SRV" \
    --log-file "$W/bridge.log" --quiet > "$W/bridge.out" 2>&1 &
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

python3 - "$P_BRG" "$P_TLS_BRG" "$W/cert.pem" "$W/bridge.log" "$ROOT" <<'PY'
import base64, hashlib, json, os, re, socket, ssl, struct, sys, time, urllib.request

brg_port, tls_brg_port, cert_path, bridge_log, root = (
    int(sys.argv[1]), int(sys.argv[2]), sys.argv[3], sys.argv[4], sys.argv[5]
)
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
has_react_dist = os.path.isfile(os.path.join(root, "web", "dist", "index.html"))
with urllib.request.urlopen(f"http://127.0.0.1:{brg_port}/") as r:
    html = r.read().decode()
    if has_react_dist:
        ok("HTTP GET / serves built React TeamFlow SPA", r.status == 200 and "<title>TeamFlow</title>" in html and 'id="root"' in html)
        m_js = re.search(r'src="(/assets/[^"]+\.js)"', html)
        m_css = re.search(r'href="(/assets/[^"]+\.css)"', html)
        js_ok = css_ok = False
        if m_js:
            with urllib.request.urlopen(f"http://127.0.0.1:{brg_port}{m_js.group(1)}") as rj:
                js_body = rj.read().decode()
                js_ok = rj.status == 200 and "RTCPeerConnection" in js_body
        if m_css:
            with urllib.request.urlopen(f"http://127.0.0.1:{brg_port}{m_css.group(1)}") as rc_css:
                css_ok = rc_css.status == 200 and "--blue:" in rc_css.read().decode()
        ok("HTTP GET /assets/*.js and *.css serve React bundle", js_ok and css_ok)
        with urllib.request.urlopen(f"http://127.0.0.1:{brg_port}/projects/1") as rspa:
            ok("HTTP SPA route fallback serves index.html", rspa.status == 200 and 'id="root"' in rspa.read().decode())
    else:
        ok("HTTP GET / serves fallback TeamFlow WebRTC UI", r.status == 200 and "TeamFlow WebRTC Call Client" in html)
        with urllib.request.urlopen(f"http://127.0.0.1:{brg_port}/app.js") as rj:
            ok("HTTP GET /app.js serves WebRTC mesh client script", rj.status == 200 and "RTCPeerConnection" in rj.read().decode())

with urllib.request.urlopen(f"http://127.0.0.1:{brg_port}/health") as r:
    h = json.loads(r.read().decode())
    ok("HTTP GET /health reports bridge status OK", r.status == 200 and h["status"] == "ok" and h["tls"] is False)

# 2. Two WebSocket peers: auth, project, task, separate-socket file transfer, WebRTC signaling
alice = WsPeer(brg_port)
bob = WsPeer(brg_port)

assert alice.rpc("REGISTER", {"username": "alice", "password": "alicepass1"})["status"] == "OK"
assert bob.rpc("REGISTER", {"username": "bob", "password": "bobpass12"})["status"] == "OK"
assert alice.rpc("LOGIN", {"username": "alice", "password": "alicepass1"})["status"] == "OK"
assert bob.rpc("LOGIN", {"username": "bob", "password": "bobpass12"})["status"] == "OK"
assert alice.rpc("CREATE_PROJECT", {"name": "Video Proj", "operation_id": "e0000000-0000-4000-8000-000000000001"})["status"] == "OK"
ri_bad = alice.rpc("INVITE_MEMBER", {"project_id": 1, "username": "ghost_user", "operation_id": "e0000000-0000-4000-8000-000000000099"})
ri_ok = alice.rpc("INVITE_MEMBER", {"project_id": 1, "username": "bob", "operation_id": "e0000000-0000-4000-8000-000000000002"})
ok("bridge WS: INVITE_MEMBER by username succeeds and unknown username -> NOT_FOUND",
   ri_ok["status"] == "OK" and ri_bad["status"] == "ERROR" and ri_bad["error"]["code"] == "NOT_FOUND")
assert bob.rpc("RESPOND_INVITE", {"invitation_id": 1, "accept": True, "operation_id": "e0000000-0000-4000-8000-000000000003"})["status"] == "OK"
assert alice.wait_event("MEMBER_JOINED") is not None

# Separate-socket file upload + GET_TASK files[] + separate-socket download via WebSocket
assert alice.rpc("CREATE_TASK", {"project_id": 1, "title": "Spec PDF", "operation_id": "e0000000-0000-4000-8000-000000000010"})["status"] == "OK"
assert bob.wait_event("TASK_CREATED") is not None
assert alice.rpc("CREATE_TASK", {"project_id": 1, "title": "Carryover task", "operation_id": "e0000000-0000-4000-8000-000000000013"})["status"] == "OK"
assert bob.wait_event("TASK_CREATED") is not None

# Verify 5-stage statuses (IN_REVIEW, PASSED, COMPLETED) and COMPLETE_SPRINT carry-over
assert alice.rpc("SET_TASK_STATUS", {"task_id": 1, "status": "IN_REVIEW", "expected_version": 1, "operation_id": "e0000000-0000-4000-8000-000000000014"})["status"] == "OK"
assert bob.wait_event("TASK_UPDATED") is not None
assert alice.rpc("SET_TASK_STATUS", {"task_id": 1, "status": "PASSED", "expected_version": 2, "operation_id": "e0000000-0000-4000-8000-000000000015"})["status"] == "OK"
assert bob.wait_event("TASK_UPDATED") is not None
assert alice.rpc("SET_TASK_STATUS", {"task_id": 1, "status": "COMPLETED", "expected_version": 3, "operation_id": "e0000000-0000-4000-8000-000000000016"})["status"] == "OK"
assert bob.wait_event("TASK_UPDATED") is not None
assert alice.rpc("SET_TASK_STATUS", {"task_id": 2, "status": "IN_REVIEW", "expected_version": 1, "operation_id": "e0000000-0000-4000-8000-000000000017"})["status"] == "OK"
assert bob.wait_event("TASK_UPDATED") is not None

rcs = alice.rpc("COMPLETE_SPRINT", {"project_id": 1, "operation_id": "e0000000-0000-4000-8000-000000000018"})
ev_sp = bob.wait_event("SPRINT_COMPLETED")
gts = bob.rpc("GET_TASKS", {"project_id": 1})
tmap = {t["task_id"]: t for t in gts["data"]["tasks"]}
ok("bridge WS: 5-stage status & COMPLETE_SPRINT archives Done in Sprint 1 and carries unfinished to Sprint 2",
   rcs["status"] == "OK" and rcs["data"]["active_sprint"] == 2
   and rcs["data"]["completed_count"] == 1 and rcs["data"]["carried_over_count"] == 1
   and ev_sp is not None and ev_sp["data"]["active_sprint"] == 2
   and tmap[1]["sprint_num"] == 1 and tmap[2]["sprint_num"] == 2)

payload_bytes = b"TeamFlow separate-socket file via WS!\n" * 1500
want_sha = hashlib.sha256(payload_bytes).hexdigest()
ru = alice.rpc("UPLOAD_FILE", {
    "task_id": 1, "file_name": "spec.txt", "size": len(payload_bytes),
    "operation_id": "e0000000-0000-4000-8000-000000000011"
})
assert ru["status"] == "OK"
up_ws = WsPeer(brg_port)
assert up_ws.rpc("BIND_TRANSFER", {"upload_id": ru["data"]["upload_id"], "transfer_token": ru["data"]["transfer_token"]})["status"] == "OK"
idx = 0
for off in range(0, len(payload_bytes), 32768):
    chunk = payload_bytes[off:off+32768]
    assert up_ws.rpc("FILE_CHUNK", {
        "upload_id": ru["data"]["upload_id"], "index": idx, "content_b64": base64.b64encode(chunk).decode()
    })["status"] == "OK"
    idx += 1
rf = up_ws.rpc("FINISH_UPLOAD", {
    "upload_id": ru["data"]["upload_id"], "operation_id": "e0000000-0000-4000-8000-000000000012"
})
up_ws.close()
ev_fa_bob = bob.wait_event("FILE_ATTACHED")
ev_fa_alice = alice.wait_event("FILE_ATTACHED")
gt = bob.rpc("GET_TASK", {"task_id": 1})
files_list = gt["data"].get("files", [])
ok("bridge WS: separate-socket upload + GET_TASK returns files[] with SHA-256",
   rf["status"] == "OK" and rf["data"]["hash"] == want_sha
   and ev_fa_bob is not None and ev_fa_alice is not None
   and len(files_list) == 1 and files_list[0]["hash"] == want_sha)

rd = bob.rpc("DOWNLOAD_FILE", {"file_id": rf["data"]["file_id"]})
dl_ws = WsPeer(brg_port)
assert dl_ws.rpc("BIND_DOWNLOAD", {"download_id": rd["data"]["download_id"], "token": rd["data"]["token"]})["status"] == "OK"
assert dl_ws.rpc("READ_FILE", {"download_id": rd["data"]["download_id"], "offset": 0})["status"] == "OK"
dl_buf = bytearray()
dl_done = False
while not dl_done:
    ev = dl_ws.wait_event("FILE_CHUNK", timeout=1.0)
    if ev is not None:
        dl_buf.extend(base64.b64decode(ev["data"]["content_b64"]))
    else:
        evc = dl_ws.wait_event("DOWNLOAD_COMPLETE", timeout=2.0)
        assert evc is not None
        dl_done = True
dl_ws.close()
ok("bridge WS: separate-socket download matches uploaded bytes & SHA-256",
   bytes(dl_buf) == payload_bytes and hashlib.sha256(dl_buf).hexdigest() == want_sha)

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

re_call = alice.rpc("END_CALL", {"call_id": cid})
ok("bridge WS: END_CALL succeeds", re_call["status"] == "OK")
alice.close()

# Bridge log file verification (M1/M2 format: UTC timestamp + redacted passwords)
time.sleep(0.1)
with open(bridge_log, "r", encoding="utf-8") as lf:
    log_text = lf.read()
ok("bridge --log-file writes M1/M2 format with passwords redacted",
   "SEND conn#1 len=" in log_text and "RECV conn#1 len=" in log_text
   and '"password":"***"' in log_text and "alicepass1" not in log_text and "bobpass12" not in log_text)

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
