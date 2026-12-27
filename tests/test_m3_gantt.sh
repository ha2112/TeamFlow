#!/bin/sh
# M3 ASCII Gantt tests: timeline bars from GET_TASKS dates, distinct status symbols (./=/#),
# unscheduled tasks, and live auto-refresh when TASK_UPDATED arrives.
cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)
W=$(mktemp -d)
PORT=$((41400 + $$ % 1000))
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

"$ROOT/server/server" -p "$PORT" -D "$DB" -l "$W/server.log" -f "$W/storage" > "$W/server.out" 2>&1 &
SERVER_PID=$!
sleep 0.4

cat > "$W/seed.in" <<'EOF'
{"kind":"REQ","id":1,"type":"REGISTER","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":2,"type":"REGISTER","data":{"username":"bob","password":"bobpass12"}}
{"kind":"REQ","id":3,"type":"LOGIN","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":4,"type":"CREATE_PROJECT","data":{"name":"Gantt Proj","operation_id":"10000000-0000-4000-8000-000000000001"}}
{"kind":"REQ","id":5,"type":"INVITE_MEMBER","data":{"project_id":1,"user_id":2,"operation_id":"10000000-0000-4000-8000-000000000002"}}
{"kind":"REQ","id":6,"type":"CREATE_TASK","data":{"project_id":1,"title":"Build chat","start_date":"2026-12-01","due_date":"2026-12-10","operation_id":"10000000-0000-4000-8000-000000000003"}}
{"kind":"REQ","id":7,"type":"CREATE_TASK","data":{"project_id":1,"title":"Build files","start_date":"2026-12-05","due_date":"2026-12-20","operation_id":"10000000-0000-4000-8000-000000000004"}}
{"kind":"REQ","id":8,"type":"CREATE_TASK","data":{"project_id":1,"title":"Unscheduled","operation_id":"10000000-0000-4000-8000-000000000005"}}
{"kind":"REQ","id":9,"type":"SET_TASK_STATUS","data":{"task_id":2,"status":"IN_PROGRESS","expected_version":1,"operation_id":"10000000-0000-4000-8000-000000000006"}}
EOF
"$ROOT/tools/rawclient" -p "$PORT" -t 300 < "$W/seed.in" > "$W/seed.out" 2>&1
printf '{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"bob","password":"bobpass12"}}\n{"kind":"REQ","id":2,"type":"RESPOND_INVITE","data":{"invitation_id":1,"accept":true,"operation_id":"10000000-0000-4000-8000-000000000007"}}\n' \
    | "$ROOT/tools/rawclient" -p "$PORT" -t 300 > "$W/bjoin.out" 2>&1

(
    echo "login alice alicepass1"
    sleep 0.3
    echo "gantt 1"
    sleep 1.4
    echo "gantt off"
    sleep 0.2
    echo "quit"
) | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/cli_alice.out" 2>&1 &
CA=$!

(
    echo "login bob bobpass12"
    sleep 0.6
    echo "tasks 1"
    sleep 0.3
    echo "status 1 COMPLETED"
    sleep 0.8
    echo "quit"
) | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/cli_bob.out" 2>&1 &
CB=$!
wait $CA $CB

check "client gantt renders date range and all 3 tasks (including unscheduled)" sh -c "
    grep -qF 'GANTT project #1 (2026-12-01 .. 2026-12-20)' '$W/cli_alice.out' &&
    grep -qF 'Build chat' '$W/cli_alice.out' &&
    grep -qF 'Build files' '$W/cli_alice.out' &&
    grep -qF '(no dates)' '$W/cli_alice.out'"
check "client gantt renders TODO (.) and PROG (=) status symbols" sh -c "
    grep -F 'Build chat' '$W/cli_alice.out' | grep -qF '[TODO]' &&
    grep -F 'Build chat' '$W/cli_alice.out' | grep -qF '....' &&
    grep -F 'Build files' '$W/cli_alice.out' | grep -qF '[PROG]' &&
    grep -F 'Build files' '$W/cli_alice.out' | grep -qF '===='"
check "client gantt auto-refreshes on TASK_UPDATED to DONE (#)" sh -c "
    grep -F 'Build chat' '$W/cli_alice.out' | grep -qF '[DONE]' &&
    grep -F 'Build chat' '$W/cli_alice.out' | grep -qF '####'"
check "gantt off disables auto-refresh cleanly" grep -qF 'GANTT auto-refresh disabled' "$W/cli_alice.out"

[ $fail -eq 0 ] && echo "ALL PASS" || echo "FAILED"
exit $fail
