#!/bin/sh
# Access-control test sweep (PLAN.md M4):
# Exercises EVERY protected action across auth/projects/invitations/tasks as:
#   1. Unauthenticated guest -> NOT_LOGGED_IN
#   2. Non-member outsider (carol) -> PERMISSION_DENIED / NOT_FOUND, 0 data leaked, 0 EVENTs
#   3. Non-owner member (bob) on owner-only actions -> PERMISSION_DENIED
set -u

cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/tf-acl.XXXXXX")
PORT=$((46100 + $$ % 1000))

cleanup() {
    kill "$SERVER_PID" 2>/dev/null || true
    wait "$SERVER_PID" 2>/dev/null || true
    rm -rf "$W"
}
trap cleanup EXIT

"$ROOT/server/server" -p "$PORT" -D "$W/acl.db" -l "$W/acl.log" > "$W/server.out" 2>&1 &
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
for p, u, pw in [(alice, "alice", "alicepass1"), (bob, "bob", "bobpass12"), (carol, "carol", "carolpass1")]:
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

# ---- 1. Guest sweep (all 13 protected actions -> NOT_LOGGED_IN) ----
guest_actions = [
    ("LOGOUT", {}),
    ("LIST_PROJECTS", {}),
    ("GET_PROJECT", {"project_id": 1}),
    ("GET_PROJECT_MEMBERS", {"project_id": 1}),
    ("CREATE_PROJECT", {"name": "Guest Proj", "operation_id": op()}),
    ("INVITE_MEMBER", {"project_id": 1, "user_id": 3, "operation_id": op()}),
    ("LIST_INVITATIONS", {}),
    ("RESPOND_INVITE", {"invitation_id": inv_dave, "accept": True, "operation_id": op()}),
    ("CREATE_TASK", {"project_id": 1, "title": "G", "operation_id": op()}),
    ("UPDATE_TASK", {"task_id": 1, "expected_version": 1, "patch": {"title": "G"}, "operation_id": op()}),
    ("SET_TASK_STATUS", {"task_id": 1, "status": "IN_PROGRESS", "expected_version": 1, "operation_id": op()}),
    ("GET_TASKS", {"project_id": 1}),
    ("GET_TASK", {"task_id": 1}),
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
]
for typ, data in carol_denied:
    expect_err(f"outsider {typ} -> PERMISSION_DENIED", carol.rpc(typ, data), "PERMISSION_DENIED")

expect_err("outsider RESPOND_INVITE on other's invite -> NOT_FOUND",
           carol.rpc("RESPOND_INVITE", {"invitation_id": inv_dave, "accept": True, "operation_id": op()}), "NOT_FOUND")

r_lp = carol.rpc("LIST_PROJECTS", {})
checks.append(("outsider LIST_PROJECTS sees only project 2 (no leak of project 1)",
               r_lp["status"] == "OK" and [p["project_id"] for p in r_lp["data"]["projects"]] == [2], r_lp))
r_li = carol.rpc("LIST_INVITATIONS", {})
checks.append(("outsider LIST_INVITATIONS sees 0 of other users' invitations",
               r_li["status"] == "OK" and r_li["data"]["invitations"] == [], r_li))
time.sleep(0.1)
checks.append(("outsider carol received 0 EVENTs across entire project 1 activity", len(carol.events) == 0, carol.events))

# ---- 3. Non-owner member bob on owner-only actions ----
expect_err("non-owner member INVITE_MEMBER -> PERMISSION_DENIED",
           bob.rpc("INVITE_MEMBER", {"project_id": 1, "user_id": 3, "operation_id": op()}), "PERMISSION_DENIED")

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
