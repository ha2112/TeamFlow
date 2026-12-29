#!/bin/sh
# M2 tests: accounts, projects, invitations, tasks, push events (PLAN.md M2 checks).
# Three clients run at once on a fresh database; sleeps order their steps:
#   alice (owner), bob (invited member), carol (outsider: denied, receives no events).
cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)
W=$(mktemp -d)
PORT=$((40000 + $$ % 1000))
DB="$W/tf.db"
fail=0

cleanup() {
    kill "$SERVER_PID" 2>/dev/null
    wait "$SERVER_PID" 2>/dev/null
    rm -rf "$W"
}
trap cleanup EXIT

pass() { echo "PASS $1"; }
bad() { echo "FAIL $1"; fail=1; }
check() { d=$1; shift; if "$@"; then pass "$d"; else bad "$d"; fi; }
# has <who> <fixed text> [count]: output of <who> contains text exactly count times (default 1)
has() { [ "$(grep -cF -- "$2" "$W/$1.out")" -eq "${3:-1}" ]; }
sql() { sqlite3 "$DB" "$1"; }

"$ROOT/server/server" -p "$PORT" -D "$DB" -l "$W/server.log" -f "$W/storage" > "$W/server.out" 2>&1 &
SERVER_PID=$!
sleep 0.5

# ---- 1. Accounts (one guest connection) -------------------------------------------
cat > "$W/setup.in" <<'EOF'
{"kind":"REQ","id":1,"type":"LIST_PROJECTS","data":{}}
{"kind":"REQ","id":2,"type":"REGISTER","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":3,"type":"REGISTER","data":{"username":"bob","password":"bobpass12"}}
{"kind":"REQ","id":4,"type":"REGISTER","data":{"username":"carol","password":"carolpass1"}}
{"kind":"REQ","id":5,"type":"REGISTER","data":{"username":"alice","password":"another12"}}
{"kind":"REQ","id":6,"type":"REGISTER","data":{"username":"dave","password":"short"}}
{"kind":"REQ","id":7,"type":"REGISTER","data":{"username":"da ve","password":"davepass1"}}
{"kind":"REQ","id":8,"type":"LOGIN","data":{"username":"alice","password":"wrongpass"}}
{"kind":"REQ","id":9,"type":"LOGIN","data":{"username":"nobody","password":"whatever1"}}
EOF
"$ROOT/tools/rawclient" -p "$PORT" -t 500 < "$W/setup.in" > "$W/setup.out" 2>&1

check "guest request -> NOT_LOGGED_IN" has setup '"id":1,"status":"ERROR","error":{"code":"NOT_LOGGED_IN"'
check "register alice/bob/carol -> user_id 1,2,3" sh -c "
    grep -qF '\"id\":2,\"status\":\"OK\",\"data\":{\"user_id\":1}' '$W/setup.out' &&
    grep -qF '\"id\":3,\"status\":\"OK\",\"data\":{\"user_id\":2}' '$W/setup.out' &&
    grep -qF '\"id\":4,\"status\":\"OK\",\"data\":{\"user_id\":3}' '$W/setup.out'"
check "duplicate username -> USERNAME_TAKEN" has setup '"id":5,"status":"ERROR","error":{"code":"USERNAME_TAKEN"'
check "password under 8 characters -> INVALID_REQUEST" has setup '"id":6,"status":"ERROR","error":{"code":"INVALID_REQUEST"'
check "username with a space -> INVALID_REQUEST" has setup '"id":7,"status":"ERROR","error":{"code":"INVALID_REQUEST"'
check "wrong password -> INVALID_CREDENTIALS" has setup '"id":8,"status":"ERROR","error":{"code":"INVALID_CREDENTIALS"'
check "unknown user -> INVALID_CREDENTIALS" has setup '"id":9,"status":"ERROR","error":{"code":"INVALID_CREDENTIALS"'
check "passwords stored as PBKDF2 hashes" [ "$(sql "SELECT COUNT(*) FROM users WHERE password_hash LIKE 'pbkdf2_sha256\$100000\$%'")" -eq 3 ]

# ---- 2. Three clients at once ---------------------------------------------------------
cat > "$W/alice.in" <<'EOF'
!sleep 200
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":2,"type":"CREATE_PROJECT","data":{"name":"TeamFlow demo"}}
{"kind":"REQ","id":5,"type":"INVITE_MEMBER","data":{"project_id":1,"user_id":2}}
!sleep 1500
{"kind":"REQ","id":7,"type":"CREATE_TASK","data":{"project_id":1,"title":"Write protocol","assignee_id":2,"start_date":"2026-12-01","due_date":"2026-12-10"}}
{"kind":"REQ","id":8,"type":"CREATE_TASK","data":{"project_id":1,"title":"Bad assignee","assignee_id":3}}
{"kind":"REQ","id":9,"type":"CREATE_TASK","data":{"project_id":1,"title":"Bad dates","start_date":"2026-12-10","due_date":"2026-12-01"}}
{"kind":"REQ","id":10,"type":"CREATE_TASK","data":{"project_id":1,"title":"Bad date","due_date":"2026-02-30"}}
!sleep 1500
{"kind":"REQ","id":11,"type":"UPDATE_TASK","data":{"task_id":1,"expected_version":2,"patch":{"title":"Write protocol spec"}}}
{"kind":"REQ","id":12,"type":"UPDATE_TASK","data":{"task_id":1,"expected_version":3,"patch":{"status":"COMPLETED"}}}
{"kind":"REQ","id":13,"type":"GET_TASKS","data":{"project_id":1}}
{"kind":"REQ","id":14,"type":"GET_PROJECT_MEMBERS","data":{"project_id":1}}
{"kind":"REQ","id":15,"type":"LOGOUT","data":{}}
{"kind":"REQ","id":16,"type":"LIST_PROJECTS","data":{}}
EOF
cat > "$W/bob.in" <<'EOF'
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"bob","password":"bobpass12"}}
!sleep 1000
{"kind":"REQ","id":2,"type":"LIST_INVITATIONS","data":{"status":"PENDING"}}
{"kind":"REQ","id":3,"type":"RESPOND_INVITE","data":{"invitation_id":1,"accept":true}}
{"kind":"REQ","id":4,"type":"RESPOND_INVITE","data":{"invitation_id":1,"accept":false}}
!sleep 1500
{"kind":"REQ","id":5,"type":"SET_TASK_STATUS","data":{"task_id":1,"status":"IN_PROGRESS","expected_version":1}}
{"kind":"REQ","id":6,"type":"SET_TASK_STATUS","data":{"task_id":1,"status":"COMPLETED","expected_version":1}}
{"kind":"REQ","id":7,"type":"SET_TASK_STATUS","data":{"task_id":1,"status":"DONE","expected_version":2}}
{"kind":"REQ","id":8,"type":"LIST_PROJECTS","data":{}}
EOF
cat > "$W/carol.in" <<'EOF'
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"carol","password":"carolpass1"}}
!sleep 2000
{"kind":"REQ","id":2,"type":"INVITE_MEMBER","data":{"project_id":1,"user_id":3}}
{"kind":"REQ","id":3,"type":"GET_TASKS","data":{"project_id":1}}
{"kind":"REQ","id":4,"type":"GET_TASK","data":{"task_id":1}}
{"kind":"REQ","id":5,"type":"SET_TASK_STATUS","data":{"task_id":1,"status":"COMPLETED","expected_version":2}}
{"kind":"REQ","id":6,"type":"RESPOND_INVITE","data":{"invitation_id":1,"accept":true}}
{"kind":"REQ","id":7,"type":"GET_PROJECT","data":{"project_id":99}}
{"kind":"REQ","id":8,"type":"LOGIN","data":{"username":"carol","password":"carolpass1"}}
EOF
"$ROOT/tools/rawclient" -p "$PORT" -t 3500 < "$W/bob.in" > "$W/bob.out" 2>&1 &
B=$!
"$ROOT/tools/rawclient" -p "$PORT" -t 4000 < "$W/carol.in" > "$W/carol.out" 2>&1 &
C=$!
"$ROOT/tools/rawclient" -p "$PORT" -t 1000 < "$W/alice.in" > "$W/alice.out" 2>&1
wait $B $C

# Projects and invitations
check "create project -> project_id 1" has alice '"id":2,"status":"OK","data":{"project_id":1}'
check "invite -> invitation_id 1 PENDING" has alice '"id":5,"status":"OK","data":{"invitation_id":1,"status":"PENDING"}'
check "bob receives INVITATION_CREATED" has bob '{"kind":"EVENT","type":"INVITATION_CREATED","data":{"invitation_id":1,"project_id":1'
check "bob lists his pending invitation" has bob '"id":2,"status":"OK","data":{"invitations":[{"invitation_id":1'
check "bob accepts -> ACCEPTED" has bob '"id":3,"status":"OK","data":{"project_id":1,"status":"ACCEPTED"}'
check "alice receives MEMBER_JOINED" has alice '{"kind":"EVENT","type":"MEMBER_JOINED","data":{"project_id":1,"user_id":2}}'
check "second answer -> INVITATION_NOT_PENDING" has bob '"id":4,"status":"ERROR","error":{"code":"INVITATION_NOT_PENDING"'
check "membership saved with the acceptance" [ "$(sql "SELECT COUNT(*) FROM memberships WHERE project_id=1")" -eq 2 ]
check "bob's project list includes project 1" has bob '"id":8,"status":"OK","data":{"projects":[{"project_id":1,"name":"TeamFlow demo"'

# Tasks
check "create task -> task_id 1 version 1" has alice '"id":7,"status":"OK","data":{"task_id":1,"version":1}'
check "bob receives TASK_CREATED" has bob '{"kind":"EVENT","type":"TASK_CREATED","data":{"project_id":1,"task":{"task_id":1'
check "assignee outside project -> INVALID_REQUEST" has alice '"id":8,"status":"ERROR","error":{"code":"INVALID_REQUEST","message":"assignee 3 is not a project member"}'
check "start after due -> INVALID_REQUEST" has alice '"id":9,"status":"ERROR","error":{"code":"INVALID_REQUEST","message":"start_date must not be after due_date"}'
check "impossible date 2026-02-30 -> INVALID_REQUEST" has alice '"id":10,"status":"ERROR","error":{"code":"INVALID_REQUEST"'
check "set status v1 -> IN_PROGRESS v2" has bob '"id":5,"status":"OK","data":{"task_id":1,"status":"IN_PROGRESS","version":2}'
check "alice receives TASK_UPDATED for the status" has alice '{"kind":"EVENT","type":"TASK_UPDATED","data":{"project_id":1,"task_id":1,"status":"IN_PROGRESS","version":2}}'
check "stale version -> VERSION_CONFLICT" has bob '"id":6,"status":"ERROR","error":{"code":"VERSION_CONFLICT"'
check "unknown status -> INVALID_STATUS" has bob '"id":7,"status":"ERROR","error":{"code":"INVALID_STATUS"'
check "update title v2 -> v3" has alice '"id":11,"status":"OK","data":{"task":{"task_id":1,"project_id":1,"title":"Write protocol spec"'
check "bob receives TASK_UPDATED for the title" has bob '"type":"TASK_UPDATED","data":{"project_id":1,"task_id":1,"task":{'
check "patch cannot change status -> INVALID_REQUEST" has alice '"id":12,"status":"ERROR","error":{"code":"INVALID_REQUEST","message":"patch cannot change status"}'
check "requester gets RES, not its own EVENT" sh -c "
    [ \"\$(grep -cF '\"type\":\"TASK_UPDATED\"' '$W/alice.out')\" -eq 1 ] &&
    [ \"\$(grep -cF '\"type\":\"TASK_UPDATED\"' '$W/bob.out')\" -eq 1 ]"
check "stored task: version 3, IN_PROGRESS, new title" [ "$(sql "SELECT version||' '||status||' '||title FROM tasks WHERE id=1")" = "3 IN_PROGRESS Write protocol spec" ]
check "rejected writes left no extra tasks" [ "$(sql "SELECT COUNT(*) FROM tasks")" -eq 1 ]
check "GET_TASKS returns dates, status and version" sh -c "grep -F '\"id\":13,\"status\":\"OK\"' '$W/alice.out' | grep -qF '\"status\":\"IN_PROGRESS\",\"start_date\":\"2026-12-01\",\"due_date\":\"2026-12-10\",\"version\":3'"
check "members list has alice OWNER and bob MEMBER" has alice '"members":[{"user_id":1,"username":"alice","member_role":"OWNER"},{"user_id":2,"username":"bob","member_role":"MEMBER"}]'
check "after LOGOUT -> NOT_LOGGED_IN" has alice '"id":16,"status":"ERROR","error":{"code":"NOT_LOGGED_IN"'

# Outsider
check "non-owner invite -> PERMISSION_DENIED" has carol '"id":2,"status":"ERROR","error":{"code":"PERMISSION_DENIED"'
check "non-member GET_TASKS -> PERMISSION_DENIED" has carol '"id":3,"status":"ERROR","error":{"code":"PERMISSION_DENIED"'
check "non-member GET_TASK -> PERMISSION_DENIED" has carol '"id":4,"status":"ERROR","error":{"code":"PERMISSION_DENIED"'
check "non-member SET_TASK_STATUS -> PERMISSION_DENIED" has carol '"id":5,"status":"ERROR","error":{"code":"PERMISSION_DENIED"'
check "someone else's invitation -> NOT_FOUND" has carol '"id":6,"status":"ERROR","error":{"code":"NOT_FOUND"'
check "missing project -> NOT_FOUND" has carol '"id":7,"status":"ERROR","error":{"code":"NOT_FOUND"'
check "LOGIN while logged in -> INVALID_REQUEST" has carol '"id":8,"status":"ERROR","error":{"code":"INVALID_REQUEST"'
check "outsider received no EVENT at all" has carol '"kind":"EVENT"' 0

# Printing and logging
check "server console shows LOGIN password unaltered" grep -qF '"password":"alicepass1"' "$W/server.out"
check "server log file hides passwords" sh -c "
    ! grep -qE 'alicepass1|bobpass12|carolpass1' '$W/server.log' && grep -qF '\"password\":\"***\"' '$W/server.log'"

# ---- 3. The real client program -------------------------------------------------------
# dave registers, creates a project and a task, then sets the status using the cached version.
cat > "$W/client.in" <<'EOF'
register dave davepass1
login dave davepass1
newproject Client test project
newtask 2 2026-12-05 2026-12-20 - Try the client
status 2 COMPLETED
edit 2 title Try the client again
tasks 2
EOF
# One command every 0.3 s, like a person typing after each reply arrives.
(while IFS= read -r line; do echo "$line"; sleep 0.3; done < "$W/client.in"; sleep 0.5; echo quit) | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/client.out" 2>&1
check "client: register and login" sh -c "grep -qF 'REGISTER #1 OK' '$W/client.out' && grep -qF 'LOGIN #2 OK' '$W/client.out'"
check "client: project name with spaces" has client '"name":"Client test project"'
check "client: newtask with dates" has client 'CREATE_TASK #4 OK {"task_id":2,"version":1}'
check "client: status uses cached version 1" has client '"expected_version":1,"status":"COMPLETED"'
check "client: edit uses cached version 2" sh -c "grep -qF 'UPDATE_TASK #6 OK' '$W/client.out' && grep -qF '\"title\":\"Try the client again\"' '$W/client.out'"

# ---- 4. Remove / kick member (owner-only, FK unassign, call & transfer cleanup) -------
python3 - "$PORT" <<'PY' || fail=1
import json, socket, struct, sys, time

port = int(sys.argv[1])

class Peer:
    def __init__(self):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.buf = b""; self.nid = 1; self.events = []
    def _recv_one(self, timeout=2.0):
        self.s.settimeout(timeout)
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
        return m
    def rpc(self, typ, data):
        rid = self.nid; self.nid += 1
        body = json.dumps({"kind": "REQ", "id": rid, "type": typ, "data": data}, separators=(",", ":")).encode()
        self.s.sendall(struct.pack("!I", len(body)) + body)
        while True:
            m = self._recv_one(5.0)
            if m.get("kind") == "EVENT": self.events.append(m)
            elif m.get("kind") == "RES" and m.get("id") == rid: return m
    def wait_event(self, ev_type, timeout=2.0):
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
    def close(self): self.s.close()

alice, bob, eve = Peer(), Peer(), Peer()
assert alice.rpc("LOGIN", {"username": "alice", "password": "alicepass1"})["status"] == "OK"
assert bob.rpc("LOGIN", {"username": "bob", "password": "bobpass12"})["status"] == "OK"
re = eve.rpc("REGISTER", {"username": "eve", "password": "evepass12"})
assert re["status"] == "OK"
eve_id = re["data"]["user_id"]
assert eve.rpc("LOGIN", {"username": "eve", "password": "evepass12"})["status"] == "OK"

# Invite eve to project 1 so we have 3 members (alice owner, bob + eve members)
ri = alice.rpc("INVITE_MEMBER", {"project_id": 1, "user_id": eve_id})
assert ri["status"] == "OK"
assert eve.rpc("RESPOND_INVITE", {"invitation_id": ri["data"]["invitation_id"], "accept": True})["status"] == "OK"

# Bob has task 1 assigned (currently version 3, assignee_id 2), starts a pending upload, and joins an active call
ru = bob.rpc("UPLOAD_FILE", {"task_id": 1, "file_name": "bob.txt", "size": 5})
assert ru["status"] == "OK"
bob_upload_id, bob_token = ru["data"]["upload_id"], ru["data"]["transfer_token"]

rc = alice.rpc("CREATE_CALL", {"project_id": 1})
assert rc["status"] == "OK"
call_id = rc["data"]["call_id"]
assert bob.rpc("JOIN_CALL", {"call_id": call_id})["status"] == "OK"
assert eve.rpc("JOIN_CALL", {"call_id": call_id})["status"] == "OK"

checks = []
def chk(label, cond, info=""):
    checks.append((label, bool(cond), info))

# Validation edge cases
r_self = alice.rpc("REMOVE_MEMBER", {"project_id": 1, "user_id": 1})
chk("owner cannot remove self -> INVALID_REQUEST",
    r_self["status"] == "ERROR" and r_self["error"]["code"] == "INVALID_REQUEST", r_self)
r_nonmem = alice.rpc("REMOVE_MEMBER", {"project_id": 1, "user_id": 3})
chk("remove non-member -> NOT_FOUND",
    r_nonmem["status"] == "ERROR" and r_nonmem["error"]["code"] == "NOT_FOUND", r_nonmem)
r_member_kick = bob.rpc("REMOVE_MEMBER", {"project_id": 1, "user_id": eve_id})
chk("non-owner cannot remove member -> PERMISSION_DENIED",
    r_member_kick["status"] == "ERROR" and r_member_kick["error"]["code"] == "PERMISSION_DENIED", r_member_kick)

# Kick bob by user_id
r_kick = alice.rpc("REMOVE_MEMBER", {"project_id": 1, "user_id": 2})
chk("owner REMOVE_MEMBER bob -> OK with unassigned_tasks=1",
    r_kick["status"] == "OK" and r_kick["data"]["user_id"] == 2 and r_kick["data"]["username"] == "bob"
    and r_kick["data"]["unassigned_tasks"] == 1, r_kick)

# Events: eve gets PARTICIPANT_LEFT + MEMBER_REMOVED; bob gets MEMBER_REMOVED
ev_left = eve.wait_event("PARTICIPANT_LEFT")
chk("remaining call peer receives PARTICIPANT_LEFT when bob kicked",
    ev_left is not None and ev_left["data"]["user_id"] == 2, ev_left)
ev_eve = eve.wait_event("MEMBER_REMOVED")
chk("remaining member receives MEMBER_REMOVED",
    ev_eve is not None and ev_eve["data"]["project_id"] == 1 and ev_eve["data"]["user_id"] == 2, ev_eve)
ev_bob = bob.wait_event("MEMBER_REMOVED")
chk("kicked member receives MEMBER_REMOVED",
    ev_bob is not None and ev_bob["data"]["project_id"] == 1 and ev_bob["data"]["user_id"] == 2, ev_bob)

# Task 1 was unassigned and bumped to version 4
rt = alice.rpc("GET_TASK", {"task_id": 1})
chk("kicked member's task unassigned and version incremented",
    rt["status"] == "OK" and rt["data"]["task"]["assignee_id"] is None and rt["data"]["task"]["version"] == 4, rt)

# Bob loses all access and his pending upload token is revoked
chk("kicked member GET_TASKS -> PERMISSION_DENIED",
    bob.rpc("GET_TASKS", {"project_id": 1})["error"]["code"] == "PERMISSION_DENIED")
chk("kicked member SEND_CHAT -> PERMISSION_DENIED",
    bob.rpc("SEND_CHAT", {"project_id": 1, "text": "still here?"})["error"]["code"] == "PERMISSION_DENIED")
rlp = bob.rpc("LIST_PROJECTS", {})
chk("kicked member LIST_PROJECTS excludes project 1",
    rlp["status"] == "OK" and rlp["data"]["projects"] == [], rlp)

fs = Peer()
rb = fs.rpc("BIND_TRANSFER", {"upload_id": bob_upload_id, "transfer_token": bob_token})
chk("kicked member's pending upload token revoked -> TRANSFER_EXPIRED",
    rb["status"] == "ERROR" and rb["error"]["code"] == "TRANSFER_EXPIRED", rb)
fs.close()

# Owner can re-invite bob, and kick eve by username
r_reinv = alice.rpc("INVITE_MEMBER", {"project_id": 1, "user_id": 2})
chk("kicked member can be re-invited", r_reinv["status"] == "OK", r_reinv)

r_kick_uname = alice.rpc("REMOVE_MEMBER", {"project_id": 1, "username": "eve"})
chk("owner REMOVE_MEMBER by username -> OK",
    r_kick_uname["status"] == "OK" and r_kick_uname["data"]["user_id"] == eve_id, r_kick_uname)

alice.close(); bob.close(); eve.close()
bad = False
for label, ok, info in checks:
    if ok:
        print("PASS " + label)
    else:
        print(f"FAIL {label}: {info}")
        bad = True
sys.exit(1 if bad else 0)
PY

# Verify real CLI `kick` command end-to-end (alice re-invites carol, carol accepts, alice runs `kick 1 3`)
cat > "$W/cli_kick_alice.in" <<'EOF'
login alice alicepass1
invite 1 3
EOF
(while IFS= read -r line; do echo "$line"; sleep 0.25; done < "$W/cli_kick_alice.in"; sleep 0.4; echo quit) | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/cli_kick_a1.out" 2>&1
INV_CAROL=$(sql "SELECT id FROM invitations WHERE project_id=1 AND invitee_id=3 AND status='PENDING' ORDER BY id DESC LIMIT 1")
cat > "$W/cli_kick_carol.in" <<EOF
login carol carolpass1
accept $INV_CAROL
EOF
(while IFS= read -r line; do echo "$line"; sleep 0.25; done < "$W/cli_kick_carol.in"; sleep 0.4; echo quit) | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/cli_kick_c.out" 2>&1
cat > "$W/cli_kick_a2.in" <<'EOF'
login alice alicepass1
kick 1 3
EOF
(while IFS= read -r line; do echo "$line"; sleep 0.25; done < "$W/cli_kick_a2.in"; sleep 0.4; echo quit) | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/cli_kick_a2.out" 2>&1
check "client: kick command removes member" sh -c "grep -qF 'REMOVE_MEMBER #2 OK' '$W/cli_kick_a2.out' && [ \"\$(sqlite3 '$DB' 'SELECT COUNT(*) FROM memberships WHERE project_id=1 AND user_id=3')\" -eq 0 ]"

[ $fail -eq 0 ] && echo "ALL PASS" || echo "FAILED"
exit $fail
