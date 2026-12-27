#!/bin/sh
# End-to-end tests for M4 calls, WebRTC signaling (>64 KiB SDP), and Janus SFU HTTP adapter.
set -u

cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/tf-m4-calls.XXXXXX")
BASE_PORT=$((43100 + $$ % 1000))
P_CALL=$BASE_PORT
P_SFU=$((BASE_PORT + 1))
P_JANUS=$((BASE_PORT + 2))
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

# =======================================================================================
# Part 1: Call lifecycle & WebRTC signaling (relay mode + 100 KiB SDP > 64 KiB limit)
# =======================================================================================
"$ROOT/server/server" -p "$P_CALL" -D "$W/call.db" -l "$W/call.log" -f "$W/call_storage" > "$W/call.out" 2>&1 &
PIDS="$PIDS $!"
sleep 0.4

python3 - "$P_CALL" <<'PY'
import json, socket, struct, sys, time

port = int(sys.argv[1])

class Peer:
    def __init__(self):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.buf = b""
        self.nid = 1
        self.events = []
    def send(self, typ, data):
        rid = self.nid; self.nid += 1
        body = json.dumps({"kind": "REQ", "id": rid, "type": typ, "data": data}, separators=(",", ":")).encode()
        self.s.sendall(struct.pack("!I", len(body)) + body)
        return rid
    def _recv_one(self, timeout=5.0):
        self.s.settimeout(timeout)
        while len(self.buf) < 4:
            ch = self.s.recv(65536)
            assert ch, "unexpected EOF"
            self.buf += ch
        n = struct.unpack("!I", self.buf[:4])[0]
        while len(self.buf) < 4 + n:
            ch = self.s.recv(65536)
            assert ch, "unexpected EOF"
            self.buf += ch
        msg = json.loads(self.buf[4:4+n].decode())
        self.buf = self.buf[4+n:]
        return msg
    def rpc(self, typ, data):
        rid = self.send(typ, data)
        while True:
            m = self._recv_one()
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
                m = self._recv_one(max(0.05, end - time.time()))
            except socket.timeout:
                break
            if m.get("kind") == "EVENT":
                if m.get("type") == ev_type:
                    return m
                self.events.append(m)
        return None
    def close(self):
        self.s.close()

res = []
def ok(name, cond):
    res.append((name, bool(cond)))

alice, bob, carol = Peer(), Peer(), Peer()
assert alice.rpc("REGISTER", {"username": "alice", "password": "alicepass1"})["status"] == "OK"
assert bob.rpc("REGISTER", {"username": "bob", "password": "bobpass12"})["status"] == "OK"
assert carol.rpc("REGISTER", {"username": "carol", "password": "carolpass1"})["status"] == "OK"
assert alice.rpc("LOGIN", {"username": "alice", "password": "alicepass1"})["status"] == "OK"
assert bob.rpc("LOGIN", {"username": "bob", "password": "bobpass12"})["status"] == "OK"
assert carol.rpc("LOGIN", {"username": "carol", "password": "carolpass1"})["status"] == "OK"
assert alice.rpc("CREATE_PROJECT", {"name": "Calls", "operation_id": "a0000000-0000-4000-8000-000000000001"})["status"] == "OK"
assert alice.rpc("INVITE_MEMBER", {"project_id": 1, "user_id": 2, "operation_id": "a0000000-0000-4000-8000-000000000002"})["status"] == "OK"
assert bob.rpc("RESPOND_INVITE", {"invitation_id": 1, "accept": True, "operation_id": "a0000000-0000-4000-8000-000000000003"})["status"] == "OK"

r0 = alice.rpc("GET_ACTIVE_CALL", {"project_id": 1})
ok("GET_ACTIVE_CALL before call -> null", r0["status"] == "OK" and r0["data"]["call"] is None)

op_call = "a0000000-0000-4000-8000-000000000004"
rc1 = alice.rpc("CREATE_CALL", {"project_id": 1, "operation_id": op_call})
rc1_dup = alice.rpc("CREATE_CALL", {"project_id": 1, "operation_id": op_call})
cid = rc1["data"]["call_id"]
alice_pc = rc1["data"]["pc_id"]
ev_start = bob.wait_event("CALL_STARTED")
ok("CREATE_CALL -> active call + pc_id + ice_servers + CALL_STARTED push",
   rc1["status"] == "OK" and cid == 1 and alice_pc and len(rc1["data"]["ice_servers"]) >= 1
   and ev_start is not None and ev_start["data"]["call_id"] == 1)
ok("CREATE_CALL duplicate operation_id -> cached result",
   rc1_dup["status"] == "OK" and rc1_dup["data"]["call_id"] == 1 and rc1_dup["data"]["pc_id"] == alice_pc)

rc_second = alice.rpc("CREATE_CALL", {"project_id": 1, "operation_id": "a0000000-0000-4000-8000-000000000005"})
ok("second active CREATE_CALL in same project -> INVALID_REQUEST",
   rc_second["status"] == "ERROR" and rc_second["error"]["code"] == "INVALID_REQUEST")

rc_out = carol.rpc("JOIN_CALL", {"call_id": cid})
ok("non-member JOIN_CALL -> PERMISSION_DENIED",
   rc_out["status"] == "ERROR" and rc_out["error"]["code"] == "PERMISSION_DENIED")

rj = bob.rpc("JOIN_CALL", {"call_id": cid})
bob_pc = rj["data"]["pc_id"]
ev_join = alice.wait_event("PARTICIPANT_JOINED")
ok("bob JOIN_CALL -> pc_id + PARTICIPANT_JOINED push",
   rj["status"] == "OK" and bob_pc and ev_join is not None and ev_join["data"]["user_id"] == 2)

ra = alice.rpc("GET_ACTIVE_CALL", {"project_id": 1})
ok("GET_ACTIVE_CALL shows 2 active participants",
   ra["status"] == "OK" and ra["data"]["call"]["call_id"] == 1 and len(ra["data"]["call"]["participants"]) == 2)

# Large SDP (>64 KiB, <256 KiB) tests the slide 20 SDP frame size exception!
big_sdp = "v=0\r\no=- 1 2 IN IP4 127.0.0.1\r\ns=TeamFlow\r\n" + ("a=ext:" + "x" * 90 + "\r\n") * 1000
assert len(big_sdp) > 65536
rsdp = alice.rpc("RTC_DESCRIPTION", {
    "call_id": cid, "pc_id": alice_pc, "negotiation_id": "neg-1",
    "description": {"type": "offer", "sdp": big_sdp}
})
ev_sdp = bob.wait_event("RTC_DESCRIPTION")
ok("RTC_DESCRIPTION (>64 KiB SDP offer) accepted and relayed to bob",
   rsdp["status"] == "OK" and ev_sdp is not None and ev_sdp["data"]["description"]["type"] == "offer"
   and ev_sdp["data"]["description"]["sdp"] == big_sdp)

rsdp2 = bob.rpc("RTC_DESCRIPTION", {
    "call_id": cid, "pc_id": bob_pc, "negotiation_id": "neg-1",
    "description": {"type": "answer", "sdp": "v=0\r\ns=Answer\r\n"}
})
ev_sdp2 = alice.wait_event("RTC_DESCRIPTION")
ok("RTC_DESCRIPTION (answer) relayed from bob to alice",
   rsdp2["status"] == "OK" and ev_sdp2 is not None and ev_sdp2["data"]["description"]["type"] == "answer")

rice1 = alice.rpc("ICE_CANDIDATE", {
    "call_id": cid, "pc_id": alice_pc, "negotiation_id": "neg-1",
    "candidate": {"candidate": "candidate:1 1 UDP 2122252543 127.0.0.1 50000 typ host", "sdpMid": "0", "sdpMLineIndex": 0}
})
ev_ice1 = bob.wait_event("ICE_CANDIDATE")
rice2 = alice.rpc("ICE_CANDIDATE", {"call_id": cid, "pc_id": alice_pc, "negotiation_id": "neg-1", "candidate": None})
ev_ice2 = bob.wait_event("ICE_CANDIDATE")
ok("ICE_CANDIDATE (object and null end-of-candidates) relayed",
   rice1["status"] == "OK" and rice2["status"] == "OK"
   and ev_ice1 is not None and "typ host" in ev_ice1["data"]["candidate"]["candidate"]
   and ev_ice2 is not None and ev_ice2["data"]["candidate"] is None)

r_badsig1 = alice.rpc("RTC_DESCRIPTION", {
    "call_id": cid, "pc_id": "wrong-pc", "negotiation_id": "neg-1",
    "description": {"type": "offer", "sdp": "v=0"}
})
r_badsig2 = alice.rpc("RTC_DESCRIPTION", {
    "call_id": cid, "pc_id": alice_pc, "negotiation_id": "neg-1",
    "description": {"type": "bogus", "sdp": "v=0"}
})
ok("invalid pc_id and invalid SDP type -> INVALID_SIGNAL",
   r_badsig1["status"] == "ERROR" and r_badsig1["error"]["code"] == "INVALID_SIGNAL"
   and r_badsig2["status"] == "ERROR" and r_badsig2["error"]["code"] == "INVALID_SIGNAL")

rl = bob.rpc("LEAVE_CALL", {"call_id": cid})
ev_left = alice.wait_event("PARTICIPANT_LEFT")
ok("LEAVE_CALL -> PARTICIPANT_LEFT pushed",
   rl["status"] == "OK" and ev_left is not None and ev_left["data"]["user_id"] == 2)

# Rejoin, then drop socket abruptly -> server auto-detaches and pushes PARTICIPANT_LEFT
rj2 = bob.rpc("JOIN_CALL", {"call_id": cid})
assert rj2["status"] == "OK"
bob.close()
ev_drop = alice.wait_event("PARTICIPANT_LEFT")
ok("participant disconnect auto-leaves call -> PARTICIPANT_LEFT",
   ev_drop is not None and ev_drop["data"]["user_id"] == 2)

# Bob reconnects: non-owner END_CALL -> PERMISSION_DENIED; owner END_CALL -> CALL_ENDED
bob = Peer()
assert bob.rpc("LOGIN", {"username": "bob", "password": "bobpass12"})["status"] == "OK"
re_bob = bob.rpc("END_CALL", {"call_id": cid})
ok("non-owner END_CALL -> PERMISSION_DENIED",
   re_bob["status"] == "ERROR" and re_bob["error"]["code"] == "PERMISSION_DENIED")

re_alice = alice.rpc("END_CALL", {"call_id": cid})
ev_end = bob.wait_event("CALL_ENDED")
ok("owner END_CALL -> ENDED + CALL_ENDED push",
   re_alice["status"] == "OK" and ev_end is not None and ev_end["data"]["call_id"] == cid)

rj_ended = bob.rpc("JOIN_CALL", {"call_id": cid})
rs_ended = alice.rpc("ICE_CANDIDATE", {"call_id": cid, "pc_id": alice_pc, "negotiation_id": "neg-1", "candidate": None})
ok("JOIN_CALL and signaling on ended call -> CALL_NOT_ACTIVE",
   rj_ended["status"] == "ERROR" and rj_ended["error"]["code"] == "CALL_NOT_ACTIVE"
   and rs_ended["status"] == "ERROR" and rs_ended["error"]["code"] == "CALL_NOT_ACTIVE")

# Outsider carol received zero call/signaling events
time.sleep(0.1)
ok("outsider carol received 0 call/signaling EVENTs", carol.wait_event("CALL_STARTED", 0.1) is None and len(carol.events) == 0)

alice.close(); bob.close(); carol.close()
bad_any = False
for name, passed in res:
    print(("PASS " if passed else "FAIL ") + name)
    if not passed:
        bad_any = True
sys.exit(1 if bad_any else 0)
PY
[ $? -ne 0 ] && fail=1

# Real client CLI call commands
(
    echo "login alice alicepass1"
    sleep 0.2
    echo "call 1"
    sleep 0.2
    echo "activecall 1"
    sleep 0.2
    echo "endcall 2"
    sleep 0.2
    echo "quit"
) | "$ROOT/client/client" 127.0.0.1 "$P_CALL" > "$W/cli_call.out" 2>&1
check "client CLI call/activecall/endcall commands succeed" sh -c "
    grep -qF 'CREATE_CALL #' '$W/cli_call.out' &&
    grep -qF 'GET_ACTIVE_CALL #' '$W/cli_call.out' &&
    grep -qF 'END_CALL #' '$W/cli_call.out'"

# =======================================================================================
# Part 2: Janus SFU HTTP adapter (mock Janus + SFU_UNAVAILABLE when SFU down)
# =======================================================================================
python3 - "$P_JANUS" "$W/janus.log" <<'PY' &
import http.server, json, sys

port, log_path = int(sys.argv[1]), sys.argv[2]

class H(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args): pass
    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0"))
        body = json.loads(self.rfile.read(n).decode())
        with open(log_path, "a") as f:
            f.write(self.path + " " + json.dumps(body) + "\n")
        j = body.get("janus")
        if j == "create":
            resp = {"janus": "success", "data": {"id": 111}}
        elif j == "attach":
            resp = {"janus": "success", "data": {"id": 222}}
        elif j == "message":
            req = body.get("body", {}).get("request")
            room = body.get("body", {}).get("room", 123456)
            if req == "create":
                resp = {"janus": "success", "plugindata": {"data": {"videoroom": "created", "room": room}}}
            else:
                resp = {"janus": "success", "plugindata": {"data": {"videoroom": "destroyed", "room": room}}}
        else:
            resp = {"janus": "error"}
        raw = json.dumps(resp).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

http.server.HTTPServer(("127.0.0.1", port), H).serve_forever()
PY
JANUS_PID=$!
PIDS="$PIDS $JANUS_PID"
sleep 0.3

"$ROOT/server/server" -p "$P_SFU" -D "$W/call.db" -l "$W/sfu.log" -f "$W/sfu_storage" -S "http://127.0.0.1:$P_JANUS/janus" > "$W/sfu.out" 2>&1 &
PIDS="$PIDS $!"
sleep 0.4

python3 - "$P_SFU" "$W/janus.log" "$JANUS_PID" <<'PY'
import json, os, signal, socket, struct, sys, time

port, jlog, jpid = int(sys.argv[1]), sys.argv[2], int(sys.argv[3])

class Peer:
    def __init__(self):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.buf = b""; self.nid = 1
    def rpc(self, typ, data):
        rid = self.nid; self.nid += 1
        body = json.dumps({"kind": "REQ", "id": rid, "type": typ, "data": data}, separators=(",", ":")).encode()
        self.s.sendall(struct.pack("!I", len(body)) + body)
        while True:
            while len(self.buf) < 4: self.buf += self.s.recv(65536)
            n = struct.unpack("!I", self.buf[:4])[0]
            while len(self.buf) < 4 + n: self.buf += self.s.recv(65536)
            m = json.loads(self.buf[4:4+n].decode()); self.buf = self.buf[4+n:]
            if m.get("kind") == "RES" and m.get("id") == rid: return m
    def close(self): self.s.close()

a = Peer()
assert a.rpc("LOGIN", {"username": "alice", "password": "alicepass1"})["status"] == "OK"
r1 = a.rpc("CREATE_CALL", {"project_id": 1, "operation_id": "b0000000-0000-4000-8000-000000000001"})
ok1 = r1["status"] == "OK" and r1["data"]["sfu_room_id"].isdigit()
r2 = a.rpc("END_CALL", {"call_id": r1["data"]["call_id"]}) if ok1 else {}
time.sleep(0.2)
with open(jlog) as f:
    txt = f.read()
ok2 = ok1 and r2.get("status") == "OK" and '"request": "create"' in txt and '"request": "destroy"' in txt

# Kill Janus mock -> CREATE_CALL must fail with SFU_UNAVAILABLE (no false success)
os.kill(jpid, signal.SIGTERM)
time.sleep(0.2)
r3 = a.rpc("CREATE_CALL", {"project_id": 1, "operation_id": "b0000000-0000-4000-8000-000000000002"})
ok3 = r3["status"] == "ERROR" and r3["error"]["code"] == "SFU_UNAVAILABLE"
r4 = a.rpc("GET_ACTIVE_CALL", {"project_id": 1})
ok4 = r4["status"] == "OK" and r4["data"]["call"] is None
a.close()

bad = False
for name, c in [
    ("SFU adapter creates and destroys Janus VideoRoom over HTTP", ok2),
    ("unreachable SFU -> SFU_UNAVAILABLE and no active call saved", ok3 and ok4),
]:
    print(("PASS " if c else "FAIL ") + name)
    if not c: bad = True
sys.exit(1 if bad else 0)
PY
[ $? -ne 0 ] && fail=1

[ $fail -eq 0 ] && echo "ALL PASS" || echo "FAILED"
exit $fail
