#!/bin/sh
# End-to-end tests for M3 separate-socket file transfer (10 MiB round-trip,
# 0-byte upload/download, concurrency under active upload, error/security cases,
# logout revocation, and token expiry).
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/tf-m3-file.XXXXXX")
PORT=$((34100 + ($$ % 1000)))
PORT2=$((35100 + ($$ % 1000)))
DB="$W/tf.db"
STORAGE="$W/storage"
SERVER_PID=""
SERVER2_PID=""

cleanup() {
    [ -n "$SERVER_PID" ] && kill "$SERVER_PID" 2>/dev/null && wait "$SERVER_PID" 2>/dev/null
    [ -n "$SERVER2_PID" ] && kill "$SERVER2_PID" 2>/dev/null && wait "$SERVER2_PID" 2>/dev/null
    rm -rf "$W"
}
trap cleanup EXIT

fail=0
check() {
    name=$1; shift
    if "$@"; then
        echo "PASS $name"
    else
        echo "FAIL $name"
        fail=1
    fi
}

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        shasum -a 256 "$1" | awk '{print $1}'
    fi
}

sql() {
    sqlite3 "$DB" "$1"
}

"$ROOT/server/server" -p "$PORT" -D "$DB" -l "$W/server.log" -f "$STORAGE" > "$W/server.out" 2>&1 &
SERVER_PID=$!
sleep 0.4

# ---- 0. Seed users (alice=1, bob=2, carol=3), project 1, task 1 -----------------------
python3 - "$PORT" <<'PY'
import json, socket, struct, sys

port = int(sys.argv[1])

class Peer:
    def __init__(self):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.buf = b""
        self.nid = 1
    def rpc(self, typ, data):
        rid = self.nid; self.nid += 1
        body = json.dumps({"kind": "REQ", "id": rid, "type": typ, "data": data}, separators=(",", ":")).encode()
        self.s.sendall(struct.pack("!I", len(body)) + body)
        while True:
            while len(self.buf) < 4:
                chunk = self.s.recv(65536)
                assert chunk, "unexpected EOF"
                self.buf += chunk
            n = struct.unpack("!I", self.buf[:4])[0]
            while len(self.buf) < 4 + n:
                chunk = self.s.recv(65536)
                assert chunk, "unexpected EOF"
                self.buf += chunk
            m = json.loads(self.buf[4:4+n].decode())
            self.buf = self.buf[4+n:]
            if m.get("kind") == "RES" and m.get("id") == rid:
                return m
    def close(self):
        self.s.close()

a, b, c = Peer(), Peer(), Peer()
assert a.rpc("REGISTER", {"username": "alice", "password": "alicepass1"})["status"] == "OK"
assert b.rpc("REGISTER", {"username": "bob", "password": "bobpass12"})["status"] == "OK"
assert c.rpc("REGISTER", {"username": "carol", "password": "carolpass1"})["status"] == "OK"
assert a.rpc("LOGIN", {"username": "alice", "password": "alicepass1"})["status"] == "OK"
assert b.rpc("LOGIN", {"username": "bob", "password": "bobpass12"})["status"] == "OK"

assert a.rpc("CREATE_PROJECT", {
    "name": "Alpha", "operation_id": "50000000-0000-4000-8000-000000000001"
})["status"] == "OK"
ri = a.rpc("INVITE_MEMBER", {
    "project_id": 1, "user_id": 2, "operation_id": "50000000-0000-4000-8000-000000000002"
})
assert ri["status"] == "OK"
inv_id = ri["data"]["invitation_id"]
assert b.rpc("RESPOND_INVITE", {
    "invitation_id": inv_id, "accept": True, "operation_id": "50000000-0000-4000-8000-000000000003"
})["status"] == "OK"
assert a.rpc("CREATE_TASK", {
    "project_id": 1, "title": "Attach files",
    "operation_id": "50000000-0000-4000-8000-000000000004"
})["status"] == "OK"
a.close(); b.close(); c.close()
PY

# ---- 1. File transfer: 10 MiB binary round-trip + 0-byte file + concurrency -----------
dd if=/dev/urandom of="$W/ten_mb.bin" bs=1048576 count=10 2>/dev/null
EXPECTED_SHA=$(sha256_of "$W/ten_mb.bin")
: > "$W/empty.bin"
EMPTY_SHA=$(sha256_of "$W/empty.bin")

# Start bob (main session) to receive FILE_ATTACHED and send concurrent requests during 10 MiB upload.
(
    echo "login bob bobpass12"
    sleep 0.22
    for k in 1 2 3 4 5 6 7 8 9 10; do
        echo "tasks 1"
        sleep 0.03
    done
    sleep 3.0
    echo "quit"
) | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/conc_bob.out" 2>&1 &
CB_CONC=$!

(
    echo "login alice alicepass1"
    sleep 0.2
    echo "upload 1 $W/ten_mb.bin"
    sleep 0.2
    echo "upload 1 $W/empty.bin"
    sleep 0.5
    echo "quit"
) | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/conc_alice.out" 2>&1 &
CA_CONC=$!
wait $CA_CONC $CB_CONC

TEN_FILE_ID=$(sql "SELECT id FROM files WHERE size_bytes=10485760 LIMIT 1")
EMPTY_FILE_ID=$(sql "SELECT id FROM files WHERE size_bytes=0 LIMIT 1")

check "10 MiB upload completes with matching SHA-256" sh -c "
    [ -n '$TEN_FILE_ID' ] &&
    grep -qF 'UPLOAD COMPLETE' '$W/conc_alice.out' &&
    grep -qF 'sha256=$EXPECTED_SHA' '$W/conc_alice.out'"
check "0-byte file upload completes with matching SHA-256" sh -c "
    [ -n '$EMPTY_FILE_ID' ] &&
    grep -qF 'sha256=$EMPTY_SHA' '$W/conc_alice.out'"
check "bob receives FILE_ATTACHED for 10 MiB upload" sh -c "
    grep -F 'EVENT FILE_ATTACHED' '$W/conc_bob.out' | grep -qF '\"size_bytes\":10485760'"

# Bob downloads both the 10 MiB file and the 0-byte file on separate file sockets.
(
    echo "login bob bobpass12"
    sleep 0.2
    echo "download $TEN_FILE_ID $W/ten_mb_down.bin"
    sleep 0.2
    echo "download $EMPTY_FILE_ID $W/empty_down.bin"
    sleep 0.5
    echo "quit"
) | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/dl_bob.out" 2>&1

DOWN_SHA=$(sha256_of "$W/ten_mb_down.bin" 2>/dev/null)
EMPTY_DOWN_SHA=$(sha256_of "$W/empty_down.bin" 2>/dev/null)
check "10 MiB download round-trip matches SHA-256 and bytes" sh -c "
    [ '$DOWN_SHA' = '$EXPECTED_SHA' ] && cmp -s '$W/ten_mb.bin' '$W/ten_mb_down.bin'"
check "0-byte download round-trip matches SHA-256" sh -c "
    [ '$EMPTY_DOWN_SHA' = '$EMPTY_SHA' ] && [ ! -s '$W/empty_down.bin' ]"

# Concurrency check: Bob's GET_TASKS requests overlap Alice's 10 MiB upload with < 1 s latency.
check "B queries tasks while A uploads 10 MiB: overlapped requests + all RES < 1 s (server.log)" python3 - "$W/server.log" <<'PY'
import re, sys
from datetime import datetime

log_path = sys.argv[1]
def parse_ts(s):
    return datetime.strptime(s, "%Y-%m-%dT%H:%M:%S.%fZ").timestamp()

recv_req = {}
req_events = []
chunk_times = []
with open(log_path) as f:
    for line in f:
        m = re.match(r"^(\S+) (RECV|SEND) (conn#\d+) len=\d+ (.*)$", line)
        if not m:
            continue
        ts, direction, conn, body = parse_ts(m.group(1)), m.group(2), m.group(3), m.group(4)
        if direction == "RECV" and '"type":"FILE_CHUNK"' in body:
            chunk_times.append(ts)
        if direction == "RECV" and '"type":"GET_TASKS"' in body:
            idm = re.search(r'"id":(\d+)', body)
            if idm:
                recv_req[(conn, idm.group(1))] = ts
        elif direction == "SEND" and '"status":"OK"' in body:
            idm = re.search(r'"id":(\d+)', body)
            if idm and (conn, idm.group(1)) in recv_req:
                t0 = recv_req.pop((conn, idm.group(1)))
                req_events.append((t0, ts - t0))

assert len(chunk_times) >= 320, f"expected >=320 chunks, got {len(chunk_times)}"
assert len(req_events) == 10, f"expected 10 GET_TASKS latencies, got {len(req_events)}"
c_first, c_last = min(chunk_times), max(chunk_times)
overlapped = [lat for t0, lat in req_events if c_first <= t0 <= c_last]
assert len(overlapped) >= 1, f"no request overlapped active upload window ({c_first}..{c_last})"
assert max(lat for _, lat in req_events) < 1.0, f"request latency too high: {req_events}"
PY

# ---- 2. File error cases, path traversal defense, retry & logout revocation -----------
python3 - "$PORT" "$W" "$STORAGE" "$DB" <<'PY'
import json, os, socket, sqlite3, struct, sys

port, work, storage, db_path = int(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4]

class Peer:
    def __init__(self):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.buf = b""
        self.nid = 1
    def send(self, typ, data):
        rid = self.nid
        self.nid += 1
        body = json.dumps({"kind": "REQ", "id": rid, "type": typ, "data": data}, separators=(",", ":")).encode()
        self.s.sendall(struct.pack("!I", len(body)) + body)
        return rid
    def recv(self):
        while len(self.buf) < 4:
            chunk = self.s.recv(65536)
            assert chunk, "unexpected EOF"
            self.buf += chunk
        n = struct.unpack("!I", self.buf[:4])[0]
        while len(self.buf) < 4 + n:
            chunk = self.s.recv(65536)
            assert chunk, "unexpected EOF"
            self.buf += chunk
        msg = json.loads(self.buf[4:4+n].decode())
        self.buf = self.buf[4+n:]
        return msg
    def rpc(self, typ, data):
        rid = self.send(typ, data)
        while True:
            m = self.recv()
            if m.get("kind") == "RES" and m.get("id") == rid:
                return m
    def close(self):
        self.s.close()

results = []
def ok(name, cond):
    results.append((name, bool(cond)))

alice = Peer()
r = alice.rpc("LOGIN", {"username": "alice", "password": "alicepass1"})
assert r["status"] == "OK"

# 1. File > 10 MiB -> FILE_TOO_LARGE
r = alice.rpc("UPLOAD_FILE", {
    "task_id": 1, "file_name": "huge.bin", "size": 10 * 1024 * 1024 + 1,
    "operation_id": "60000000-0000-4000-8000-000000000001"
})
ok("upload >10 MiB -> FILE_TOO_LARGE", r["status"] == "ERROR" and r["error"]["code"] == "FILE_TOO_LARGE")

# 2. Path traversal filename "../../evil.txt" + wrong chunk index + invalid base64 + incomplete finish + finish retry
r = alice.rpc("UPLOAD_FILE", {
    "task_id": 1, "file_name": "../../evil.txt", "size": 5,
    "operation_id": "60000000-0000-4000-8000-000000000002"
})
assert r["status"] == "OK"
uid, tok = r["data"]["upload_id"], r["data"]["transfer_token"]

# Binding on the logged-in main socket must be rejected (separate file socket required).
rb_main = alice.rpc("BIND_TRANSFER", {"upload_id": uid, "transfer_token": tok})
ok("BIND_TRANSFER on main socket rejected -> INVALID_REQUEST",
   rb_main["status"] == "ERROR" and rb_main["error"]["code"] == "INVALID_REQUEST")

fs = Peer()
rb = fs.rpc("BIND_TRANSFER", {"upload_id": uid, "transfer_token": tok})
ok("BIND_TRANSFER on separate socket -> next_index 0", rb["status"] == "OK" and rb["data"]["next_index"] == 0)

# Wrong chunk index -> INVALID_CHUNK
r_bad_idx = fs.rpc("FILE_CHUNK", {"upload_id": uid, "index": 1, "content_b64": "aGVsbG8="})
ok("wrong chunk index -> INVALID_CHUNK", r_bad_idx["status"] == "ERROR" and r_bad_idx["error"]["code"] == "INVALID_CHUNK")

# Bad base64 -> INVALID_CHUNK
r_bad_b64 = fs.rpc("FILE_CHUNK", {"upload_id": uid, "index": 0, "content_b64": "!!!not-b64!!!"})
ok("invalid base64 -> INVALID_CHUNK", r_bad_b64["status"] == "ERROR" and r_bad_b64["error"]["code"] == "INVALID_CHUNK")

# Finish before sending all bytes -> UPLOAD_INCOMPLETE
r_inc = fs.rpc("FINISH_UPLOAD", {"upload_id": uid, "operation_id": "60000000-0000-4000-8000-000000000003"})
ok("FINISH_UPLOAD with 0/5 bytes -> UPLOAD_INCOMPLETE", r_inc["status"] == "ERROR" and r_inc["error"]["code"] == "UPLOAD_INCOMPLETE")

# Send valid chunk 0 ("hello") and finish
r_ch = fs.rpc("FILE_CHUNK", {"upload_id": uid, "index": 0, "content_b64": "aGVsbG8="})
assert r_ch["status"] == "OK" and r_ch["data"]["next_index"] == 1
fin_op = "60000000-0000-4000-8000-000000000004"
r_fin = fs.rpc("FINISH_UPLOAD", {"upload_id": uid, "operation_id": fin_op})
assert r_fin["status"] == "OK"
evil_fid = r_fin["data"]["file_id"]

# Retry FINISH_UPLOAD on main socket with same operation_id -> cached result
r_retry = alice.rpc("FINISH_UPLOAD", {"upload_id": uid, "operation_id": fin_op})
ok("FINISH_UPLOAD retry on main socket -> same cached file_id",
   r_retry["status"] == "OK" and r_retry["data"]["file_id"] == evil_fid and r_retry["data"]["hash"] == r_fin["data"]["hash"])

# Check storage_path never uses "../" and no evil.txt escaped storage
con = sqlite3.connect(db_path)
row = con.execute("SELECT name, storage_path FROM files WHERE id=?", (evil_fid,)).fetchone()
con.close()
ok("client filename with ../ never becomes a server path",
   row is not None and row[0] == "../../evil.txt"
   and row[1].startswith(storage + "/file_") and ".." not in row[1]
   and os.path.isfile(row[1])
   and not os.path.exists(os.path.join(work, "evil.txt"))
   and not os.path.exists("evil.txt"))
fs.close()

# 3. CANCEL_UPLOAD removes temporary .part file
r = alice.rpc("UPLOAD_FILE", {
    "task_id": 1, "file_name": "cancel.bin", "size": 100,
    "operation_id": "60000000-0000-4000-8000-000000000005"
})
uid_c, tok_c = r["data"]["upload_id"], r["data"]["transfer_token"]
fs2 = Peer()
assert fs2.rpc("BIND_TRANSFER", {"upload_id": uid_c, "transfer_token": tok_c})["status"] == "OK"
assert fs2.rpc("FILE_CHUNK", {"upload_id": uid_c, "index": 0, "content_b64": "aGVsbG8="})["status"] == "OK"
rc = fs2.rpc("CANCEL_UPLOAD", {"upload_id": uid_c})
fs2.close()
parts = [x for x in os.listdir(storage) if x.endswith(".part")]
ok("CANCEL_UPLOAD succeeds and removes temporary file", rc["status"] == "OK" and len(parts) == 0)

# 4. Chunk exceeding declared size -> FILE_TOO_LARGE + cleans temp file
r = alice.rpc("UPLOAD_FILE", {
    "task_id": 1, "file_name": "over.bin", "size": 3,
    "operation_id": "60000000-0000-4000-8000-000000000006"
})
uid_o, tok_o = r["data"]["upload_id"], r["data"]["transfer_token"]
fs3 = Peer()
assert fs3.rpc("BIND_TRANSFER", {"upload_id": uid_o, "transfer_token": tok_o})["status"] == "OK"
r_over = fs3.rpc("FILE_CHUNK", {"upload_id": uid_o, "index": 0, "content_b64": "aGVsbG8="}) # 5 > 3
fs3.close()
parts = [x for x in os.listdir(storage) if x.endswith(".part")]
ok("chunk over declared size -> FILE_TOO_LARGE + temp cleaned",
   r_over["status"] == "ERROR" and r_over["error"]["code"] == "FILE_TOO_LARGE" and len(parts) == 0)

# 5. GET_TRANSFER_STATUS reports completed file_id
r_st = alice.rpc("GET_TRANSFER_STATUS", {"upload_id": uid})
ok("GET_TRANSFER_STATUS returns COMPLETED + file_id",
   r_st["status"] == "OK" and r_st["data"]["state"] == "COMPLETED" and r_st["data"]["file_id"] == evil_fid)

# 6. LOGOUT revokes pending upload & download grants -> TRANSFER_EXPIRED
r_u = alice.rpc("UPLOAD_FILE", {
    "task_id": 1, "file_name": "revoked.bin", "size": 5,
    "operation_id": "60000000-0000-4000-8000-000000000007"
})
r_d = alice.rpc("DOWNLOAD_FILE", {"file_id": evil_fid})
assert alice.rpc("LOGOUT", {})["status"] == "OK"
fs4 = Peer()
r_bu = fs4.rpc("BIND_TRANSFER", {"upload_id": r_u["data"]["upload_id"], "transfer_token": r_u["data"]["transfer_token"]})
r_bd = fs4.rpc("BIND_DOWNLOAD", {"token": r_d["data"]["token"]})
fs4.close()
ok("LOGOUT revokes pending upload token -> TRANSFER_EXPIRED",
   r_bu["status"] == "ERROR" and r_bu["error"]["code"] == "TRANSFER_EXPIRED")
ok("LOGOUT revokes pending download token -> TRANSFER_EXPIRED",
   r_bd["status"] == "ERROR" and r_bd["error"]["code"] == "TRANSFER_EXPIRED")
alice.close()

# 7. Outsider carol cannot upload or download
carol = Peer()
assert carol.rpc("LOGIN", {"username": "carol", "password": "carolpass1"})["status"] == "OK"
rc_up = carol.rpc("UPLOAD_FILE", {
    "task_id": 1, "file_name": "x.txt", "size": 1,
    "operation_id": "60000000-0000-4000-8000-000000000008"
})
rc_dl = carol.rpc("DOWNLOAD_FILE", {"file_id": evil_fid})
carol.close()
ok("non-member UPLOAD_FILE -> PERMISSION_DENIED", rc_up["status"] == "ERROR" and rc_up["error"]["code"] == "PERMISSION_DENIED")
ok("non-member DOWNLOAD_FILE -> PERMISSION_DENIED", rc_dl["status"] == "ERROR" and rc_dl["error"]["code"] == "PERMISSION_DENIED")

bad_any = False
for name, passed in results:
    print(("PASS " if passed else "FAIL ") + name)
    if not passed:
        bad_any = True
sys.exit(1 if bad_any else 0)
PY
[ $? -ne 0 ] && fail=1

# ---- 3. Expired token check (server with -T 1 second TTL) -----------------------------
"$ROOT/server/server" -p "$PORT2" -D "$DB" -l "$W/server2.log" -f "$STORAGE" -T 1 > "$W/server2.out" 2>&1 &
SERVER2_PID=$!
sleep 0.4

python3 - "$PORT2" "$TEN_FILE_ID" <<'PY'
import json, socket, struct, sys, time

port, fid = int(sys.argv[1]), int(sys.argv[2])

class Peer:
    def __init__(self):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.buf = b""
        self.nid = 1
    def rpc(self, typ, data):
        rid = self.nid; self.nid += 1
        body = json.dumps({"kind": "REQ", "id": rid, "type": typ, "data": data}, separators=(",", ":")).encode()
        self.s.sendall(struct.pack("!I", len(body)) + body)
        while True:
            while len(self.buf) < 4:
                self.buf += self.s.recv(65536)
            n = struct.unpack("!I", self.buf[:4])[0]
            while len(self.buf) < 4 + n:
                self.buf += self.s.recv(65536)
            m = json.loads(self.buf[4:4+n].decode())
            self.buf = self.buf[4+n:]
            if m.get("kind") == "RES" and m.get("id") == rid:
                return m
    def close(self):
        self.s.close()

a = Peer()
assert a.rpc("LOGIN", {"username": "alice", "password": "alicepass1"})["status"] == "OK"
ru = a.rpc("UPLOAD_FILE", {
    "task_id": 1, "file_name": "exp.bin", "size": 5,
    "operation_id": "70000000-0000-4000-8000-000000000001"
})
rd = a.rpc("DOWNLOAD_FILE", {"file_id": fid})
assert ru["status"] == "OK" and rd["status"] == "OK"
time.sleep(2.1)

fs = Peer()
r1 = fs.rpc("BIND_TRANSFER", {"upload_id": ru["data"]["upload_id"], "transfer_token": ru["data"]["transfer_token"]})
r2 = fs.rpc("BIND_DOWNLOAD", {"token": rd["data"]["token"]})
fs.close()
a.close()

bad = False
for name, cond in [
    ("expired upload token -> TRANSFER_EXPIRED", r1["status"] == "ERROR" and r1["error"]["code"] == "TRANSFER_EXPIRED"),
    ("expired download token -> TRANSFER_EXPIRED", r2["status"] == "ERROR" and r2["error"]["code"] == "TRANSFER_EXPIRED"),
]:
    print(("PASS " if cond else "FAIL ") + name)
    if not cond:
        bad = True
sys.exit(1 if bad else 0)
PY
[ $? -ne 0 ] && fail=1

[ $fail -eq 0 ] && echo "ALL PASS" || echo "FAILED"
exit $fail
