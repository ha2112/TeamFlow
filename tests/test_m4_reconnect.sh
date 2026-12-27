#!/bin/sh
# End-to-end tests for M4 client reconnect:
# - automatic reconnect with exponential backoff after server kill + restart
# - automatic re-LOGIN + reconnect resync (projects, invitations, tasks, chat after_message_id)
# - queued mutation retry retaining original operation_id (no duplicate in DB)
# - missed chat & task state catch-up on reconnect
# - PING idle + liveness timeout reconnect on silent server (-i 1 -t 3)
set -u

cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/tf-m4-rec.XXXXXX")
BASE_PORT=$((45100 + $$ % 1000))
P_REC=$BASE_PORT
P_DEAD=$((BASE_PORT + 1))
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

"$ROOT/server/server" -p "$P_REC" -D "$W/rec.db" -l "$W/rec.log" -f "$W/rec_storage" > "$W/rec1.out" 2>&1 &
REC1_PID=$!
PIDS="$PIDS $REC1_PID"
sleep 0.4

# Seed alice, bob, project 1, task 1
cat > "$W/rec_seed.in" <<'EOF'
{"kind":"REQ","id":1,"type":"REGISTER","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":2,"type":"REGISTER","data":{"username":"bob","password":"bobpass12"}}
{"kind":"REQ","id":3,"type":"LOGIN","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":4,"type":"CREATE_PROJECT","data":{"name":"Resync Proj","operation_id":"c0000000-0000-4000-8000-000000000001"}}
{"kind":"REQ","id":5,"type":"INVITE_MEMBER","data":{"project_id":1,"user_id":2,"operation_id":"c0000000-0000-4000-8000-000000000002"}}
{"kind":"REQ","id":6,"type":"CREATE_TASK","data":{"project_id":1,"title":"Resync task","operation_id":"c0000000-0000-4000-8000-000000000003"}}
EOF
"$ROOT/tools/rawclient" -p "$P_REC" -t 300 < "$W/rec_seed.in" > "$W/rec_seed.out" 2>&1
cat > "$W/rec_bob_join.in" <<'EOF'
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"bob","password":"bobpass12"}}
{"kind":"REQ","id":2,"type":"RESPOND_INVITE","data":{"invitation_id":1,"accept":true,"operation_id":"c0000000-0000-4000-8000-000000000004"}}
EOF
"$ROOT/tools/rawclient" -p "$P_REC" -t 300 < "$W/rec_bob_join.in" > "$W/rec_bob_join.out" 2>&1

# Run alice's client across a server kill + restart
mkfifo "$W/alice_fifo"
"$ROOT/client/client" 127.0.0.1 "$P_REC" < "$W/alice_fifo" > "$W/cli_rec.out" 2>&1 &
CLI_REC_PID=$!
PIDS="$PIDS $CLI_REC_PID"
exec 3>"$W/alice_fifo"

printf 'login alice alicepass1\n' >&3
sleep 0.3
printf 'tasks 1\n' >&3
sleep 0.2
printf 'chat 1 Before server crash\n' >&3
sleep 0.3

# Kill the server mid-session!
kill "$REC1_PID" 2>/dev/null
wait "$REC1_PID" 2>/dev/null
sleep 0.3

# Alice sends a mutation while disconnected -> client queues it with its operation_id for retry!
printf 'chat 1 Retried after reconnect\n' >&3
sleep 0.2

# Restart the server on the same port and DB
"$ROOT/server/server" -p "$P_REC" -D "$W/rec.db" -l "$W/rec2.log" -f "$W/rec_storage" > "$W/rec2.out" 2>&1 &
REC2_PID=$!
PIDS="$PIDS $REC2_PID"
sleep 0.3

# Bob sends a new message and updates task 1 while/right after server restarts
cat > "$W/rec_bob_offline.in" <<'EOF'
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"bob","password":"bobpass12"}}
{"kind":"REQ","id":2,"type":"SEND_CHAT","data":{"project_id":1,"text":"Bob message during outage","operation_id":"c0000000-0000-4000-8000-000000000005"}}
{"kind":"REQ","id":3,"type":"SET_TASK_STATUS","data":{"task_id":1,"status":"IN_PROGRESS","expected_version":1,"operation_id":"c0000000-0000-4000-8000-000000000006"}}
EOF
"$ROOT/tools/rawclient" -p "$P_REC" -t 300 < "$W/rec_bob_offline.in" > "$W/rec_bob_offline.out" 2>&1

# Wait for alice to reconnect, re-login, retry her queued chat, and catch up!
sleep 2.2
printf 'quit\n' >&3
exec 3>&-
wait "$CLI_REC_PID" 2>/dev/null

check "client reconnects automatically after server kill + restart" grep -qF "Reconnected to 127.0.0.1:$P_REC" "$W/cli_rec.out"
check "client re-LOGINs and runs reconnect resync" sh -c "
    [ \"\$(grep -cF 'LOGIN #' '$W/cli_rec.out')\" -ge 2 ] &&
    grep -qF 'RECONNECT RESYNC sent' '$W/cli_rec.out'"
check "retried mutation saved exactly once (no duplicate)" sh -c "
    [ \"\$(sqlite3 '$W/rec.db' \"SELECT COUNT(*) FROM chat_messages WHERE text='Retried after reconnect'\")\" -eq 1 ]"
check "reconnect catch-up uses after_message_id and receives missed chat and task state" sh -c "
    grep -qF '\"after_message_id\":1' '$W/cli_rec.out' &&
    grep -qF 'Bob message during outage' '$W/cli_rec.out' &&
    grep -qF '\"status\":\"IN_PROGRESS\"' '$W/cli_rec.out'"

# Liveness timeout test: silent server never replies -> client PINGs at 1 s, reconnects at 3 s
python3 - "$P_DEAD" "$W/dead_conns.txt" <<'PY' &
import socket, sys, time
s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", int(sys.argv[1])))
s.listen(8)
conns = []
for _ in range(2):
    c, _ = s.accept()
    conns.append(c)
    with open(sys.argv[2], "a") as f:
        f.write("accepted\n")
time.sleep(2)
for c in conns: c.close()
s.close()
PY
PIDS="$PIDS $!"
sleep 0.2
(sleep 4.5; echo quit) | "$ROOT/client/client" -i 1 -t 3 127.0.0.1 "$P_DEAD" > "$W/cli_dead.out" 2>&1
check "client PING idle + timeout triggers reconnect on silent server" sh -c "
    grep -qF '\"type\":\"PING\"' '$W/cli_dead.out' &&
    grep -qF 'No reply from server for 3 s, reconnecting...' '$W/cli_dead.out' &&
    [ \"\$(wc -l < '$W/dead_conns.txt')\" -ge 2 ]"

[ $fail -eq 0 ] && echo "ALL PASS" || echo "FAILED"
exit $fail
