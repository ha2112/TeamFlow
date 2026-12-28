#!/bin/sh
# Access-control test sweep (PLAN.md M4):
# Tries EVERY protected action across projects/tasks/chat/comments/DM/files/calls as:
#   1. Unauthenticated guest -> NOT_LOGGED_IN
#   2. Non-member outsider (carol) -> PERMISSION_DENIED / NOT_FOUND, 0 data leaked, 0 EVENTs
#   3. Non-owner member (bob) on owner-only actions -> PERMISSION_DENIED
cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)
W=$(mktemp -d)
PORT=$((44000 + $$ % 1000))
fail=0

cleanup() {
    kill "$SERVER_PID" 2>/dev/null
    wait "$SERVER_PID" 2>/dev/null
    rm -rf "$W"
}
trap cleanup EXIT

"$ROOT/server/server" -p "$PORT" -D "$W/acl.db" -l "$W/acl.log" -f "$W/storage" > "$W/server.out" 2>&1 &
SERVER_PID=$!
sleep 0.4

python3 - "$PORT" <<'PY'
import json, socket, struct, sys, time

port = int(sys.argv[1])

class Peer:
    def __init__(self):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.buf = b""; self.nid = 1; self.events = []
    def rpc(self, typ, data):
        rid = self.nid; self.nid += 1
        body = json.dumps({"kind": "REQ", "id": rid, "type": typ, "data": data}, separators=(",", ":")).encode()
        self.s.sendall(struct.pack("!I", len(body)) + body)
        while True:
            while len(self.buf) < 4:
                ch = self.s.recv(65536)
                assert ch, "EOF"
                self.buf += ch
            n = struct.unpack("!I", self.buf[:4])[0]
            while len(self.buf) < 4 + n:
                ch = self.s.recv(65536)
                assert ch, "EOF"
                self.buf += ch
            m = json.loads(self.buf[4:4+n].decode()); self.buf = self.buf[4+n:]
            if m.get("kind") == "EVENT": self.events.append(m)
            elif m.get("kind") == "RES" and m.get("id") == rid: return m
    def close(self): self.s.close()

# Setup: alice owns project 1 (with bob as member); carol owns project 2 (outsider to project 1).
alice, bob, carol, guest = Peer(), Peer(), Peer(), Peer()
for i, (p, u, pw) in enumerate([(alice, "alice", "alicepass1"), (bob, "bob", "bobpass12"), (carol, "carol", "carolpass1")], 1):
    assert p.rpc("REGISTER", {"username": u, "password": pw})["status"] == "OK"
    assert p.rpc("LOGIN", {"username": u, "password": pw})["status"] == "OK"

op_i = [0]
def op():
    op_i[0] += 1
    return f"d0000000-0000-4000-8000-{op_i[0]:012d}"

assert alice.rpc("CREATE_PROJECT", {"name": "Secret P1", "operation_id": op()})["status"] == "OK"
assert carol.rpc("CREATE_PROJECT", {"name": "Carol P2", "operation_id": op()})["status"] == "OK"
assert alice.rpc("INVITE_MEMBER", {"project_id": 1, "user_id": 2, "operation_id": op()})["status"] == "OK"
assert bob.rpc("RESPOND_INVITE", {"invitation_id": 1, "accept": True, "operation_id": op()})["status"] == "OK"
assert alice.rpc("CREATE_TASK", {"project_id": 1, "title": "Secret Task", "operation_id": op()})["status"] == "OK"
assert alice.rpc("SEND_CHAT", {"project_id": 1, "text": "Secret Chat", "operation_id": op()})["status"] == "OK"
assert alice.rpc("ADD_COMMENT", {"task_id": 1, "text": "Secret Comment", "operation_id": op()})["status"] == "OK"
assert alice.rpc("SEND_DM", {"recipient_id": 2, "text": "Secret DM", "operation_id": op()})["status"] == "OK"

# Upload a file to task 1 + create a pending upload to test GET_TRANSFER_STATUS / CANCEL_UPLOAD
ru = alice.rpc("UPLOAD_FILE", {"task_id": 1, "file_name": "secret.txt", "size": 5, "operation_id": op()})
assert ru["status"] == "OK"
fs = Peer()
assert fs.rpc("BIND_TRANSFER", {"upload_id": ru["data"]["upload_id"], "transfer_token": ru["data"]["transfer_token"]})["status"] == "OK"
assert fs.rpc("FILE_CHUNK", {"upload_id": ru["data"]["upload_id"], "index": 0, "content_b64": "aGVsbG8="})["status"] == "OK"
rf = fs.rpc("FINISH_UPLOAD", {"upload_id": ru["data"]["upload_id"], "operation_id": op()})
assert rf["status"] == "OK"
file_id = rf["data"]["file_id"]
fs.close()

ru_pend = alice.rpc("UPLOAD_FILE", {"task_id": 1, "file_name": "pend.txt", "size": 5, "operation_id": op()})
pend_uid = ru_pend["data"]["upload_id"]

rc = alice.rpc("CREATE_CALL", {"project_id": 1, "operation_id": op()})
assert rc["status"] == "OK"
call_id, alice_pc = rc["data"]["call_id"], rc["data"]["pc_id"]

# Invite a 4th user dave so there is a PENDING invitation owned by someone else
dave = Peer()
assert dave.rpc("REGISTER", {"username": "dave", "password": "davepass1"})["status"] == "OK"
ri2 = alice.rpc("INVITE_MEMBER", {"project_id": 1, "user_id": 4, "operation_id": op()})
inv_dave = ri2["data"]["invitation_id"]
dave.close()

checks = []
def expect_err(label, resp, code):
    ok = (resp.get("status") == "ERROR" and resp.get("error", {}).get("code") == code)
    checks.append((label, ok, resp))

# ---- 1. Guest sweep (all protected actions -> NOT_LOGGED_IN) ----
guest_actions = [
    ("LOGOUT", {}),
    ("LIST_PROJECTS", {}),
    ("GET_PROJECT", {"project_id": 1}),
    ("GET_PROJECT_MEMBERS", {"project_id": 1}),
    ("CREATE_PROJECT", {"name": "G", "operation_id": op()}),
    ("INVITE_MEMBER", {"project_id": 1, "user_id": 3, "operation_id": op()}),
    ("LIST_INVITATIONS", {}),
    ("RESPOND_INVITE", {"invitation_id": inv_dave, "accept": True, "operation_id": op()}),
    ("CREATE_TASK", {"project_id": 1, "title": "G", "operation_id": op()}),
    ("UPDATE_TASK", {"task_id": 1, "expected_version": 1, "patch": {"title": "X"}, "operation_id": op()}),
    ("SET_TASK_STATUS", {"task_id": 1, "status": "COMPLETED", "expected_version": 1, "operation_id": op()}),
    ("GET_TASKS", {"project_id": 1}),
    ("GET_TASK", {"task_id": 1}),
    ("COMPLETE_SPRINT", {"project_id": 1, "operation_id": op()}),
    ("SEND_CHAT", {"project_id": 1, "text": "G", "operation_id": op()}),
    ("GET_CHAT_HISTORY", {"project_id": 1}),
    ("ADD_COMMENT", {"task_id": 1, "text": "G", "operation_id": op()}),
    ("GET_COMMENTS", {"task_id": 1}),
    ("SEND_DM", {"recipient_id": 1, "text": "G", "operation_id": op()}),
    ("GET_DM_HISTORY", {"peer_id": 1}),
    ("UPLOAD_FILE", {"task_id": 1, "file_name": "a", "size": 1, "operation_id": op()}),
    ("GET_TRANSFER_STATUS", {"upload_id": pend_uid}),
    ("FINISH_UPLOAD", {"upload_id": pend_uid, "operation_id": op()}),
    ("CANCEL_UPLOAD", {"upload_id": pend_uid}),
    ("DOWNLOAD_FILE", {"file_id": file_id}),
    ("CREATE_CALL", {"project_id": 1, "operation_id": op()}),
    ("JOIN_CALL", {"call_id": call_id}),
    ("LEAVE_CALL", {"call_id": call_id}),
    ("END_CALL", {"call_id": call_id}),
    ("GET_ACTIVE_CALL", {"project_id": 1}),
    ("RTC_DESCRIPTION", {"call_id": call_id, "pc_id": alice_pc, "negotiation_id": "n", "description": {"type": "offer", "sdp": "v=0"}}),
    ("ICE_CANDIDATE", {"call_id": call_id, "pc_id": alice_pc, "negotiation_id": "n", "candidate": None}),
]
guest_ok = True
guest_fail = None
for typ, data in guest_actions:
    r = guest.rpc(typ, data)
    if not (r.get("status") == "ERROR" and r.get("error", {}).get("code") == "NOT_LOGGED_IN"):
        guest_ok = False
        guest_fail = (typ, r)
        break
checks.append((f"guest sweep: all {len(guest_actions)} protected actions -> NOT_LOGGED_IN", guest_ok, guest_fail))

# ---- 2. Outsider carol sweep across project 1 ----
carol_denied = [
    ("GET_PROJECT", {"project_id": 1}),
    ("GET_PROJECT_MEMBERS", {"project_id": 1}),
    ("INVITE_MEMBER", {"project_id": 1, "user_id": 3, "operation_id": op()}),
    ("CREATE_TASK", {"project_id": 1, "title": "Hack", "operation_id": op()}),
    ("UPDATE_TASK", {"task_id": 1, "expected_version": 1, "patch": {"title": "Hack"}, "operation_id": op()}),
    ("SET_TASK_STATUS", {"task_id": 1, "status": "COMPLETED", "expected_version": 1, "operation_id": op()}),
    ("GET_TASKS", {"project_id": 1}),
    ("GET_TASK", {"task_id": 1}),
    ("COMPLETE_SPRINT", {"project_id": 1, "operation_id": op()}),
    ("SEND_CHAT", {"project_id": 1, "text": "Hack", "operation_id": op()}),
    ("GET_CHAT_HISTORY", {"project_id": 1}),
    ("ADD_COMMENT", {"task_id": 1, "text": "Hack", "operation_id": op()}),
    ("GET_COMMENTS", {"task_id": 1}),
    ("UPLOAD_FILE", {"task_id": 1, "file_name": "hack.txt", "size": 1, "operation_id": op()}),
    ("DOWNLOAD_FILE", {"file_id": file_id}),
    ("CREATE_CALL", {"project_id": 1, "operation_id": op()}),
    ("JOIN_CALL", {"call_id": call_id}),
    ("LEAVE_CALL", {"call_id": call_id}),
    ("END_CALL", {"call_id": call_id}),
    ("GET_ACTIVE_CALL", {"project_id": 1}),
    ("RTC_DESCRIPTION", {"call_id": call_id, "pc_id": alice_pc, "negotiation_id": "n", "description": {"type": "offer", "sdp": "v=0"}}),
    ("ICE_CANDIDATE", {"call_id": call_id, "pc_id": alice_pc, "negotiation_id": "n", "candidate": None}),
]
for typ, data in carol_denied:
    expect_err(f"outsider {typ} -> PERMISSION_DENIED", carol.rpc(typ, data), "PERMISSION_DENIED")

expect_err("outsider RESPOND_INVITE on other's invite -> NOT_FOUND",
           carol.rpc("RESPOND_INVITE", {"invitation_id": inv_dave, "accept": True, "operation_id": op()}), "NOT_FOUND")
expect_err("outsider GET_TRANSFER_STATUS on alice upload -> NOT_FOUND",
           carol.rpc("GET_TRANSFER_STATUS", {"upload_id": pend_uid}), "NOT_FOUND")
expect_err("outsider FINISH_UPLOAD on alice upload -> NOT_FOUND",
           carol.rpc("FINISH_UPLOAD", {"upload_id": pend_uid, "operation_id": op()}), "NOT_FOUND")
expect_err("outsider CANCEL_UPLOAD on alice upload -> NOT_FOUND",
           carol.rpc("CANCEL_UPLOAD", {"upload_id": pend_uid}), "NOT_FOUND")

r_lp = carol.rpc("LIST_PROJECTS", {})
checks.append(("outsider LIST_PROJECTS sees only project 2 (no leak of project 1)",
               r_lp["status"] == "OK" and [p["project_id"] for p in r_lp["data"]["projects"]] == [2], r_lp))
r_dm = carol.rpc("GET_DM_HISTORY", {"peer_id": 1})
checks.append(("outsider GET_DM_HISTORY with alice sees 0 of alice-bob DMs",
               r_dm["status"] == "OK" and r_dm["data"]["messages"] == [], r_dm))
time.sleep(0.1)
checks.append(("outsider carol received 0 EVENTs across entire project 1 activity", len(carol.events) == 0, carol.events))

# ---- 3. Non-owner member bob on owner-only actions ----
expect_err("non-owner member INVITE_MEMBER -> PERMISSION_DENIED",
           bob.rpc("INVITE_MEMBER", {"project_id": 1, "user_id": 3, "operation_id": op()}), "PERMISSION_DENIED")
expect_err("non-owner member END_CALL -> PERMISSION_DENIED",
           bob.rpc("END_CALL", {"call_id": call_id}), "PERMISSION_DENIED")

alice.close(); bob.close(); carol.close(); guest.close()

bad = False
for label, ok, info in checks:
    if ok:
        print("PASS " + label)
    else:
        print(f"FAIL {label}: {info}")
        bad = True
print("ALL PASS" if not bad else "FAILED")
sys.exit(1 if bad else 0)
PY
exit $?
