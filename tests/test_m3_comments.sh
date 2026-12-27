#!/bin/sh
# M3 task comments tests: ADD_COMMENT, GET_COMMENTS, COMMENT_ADDED push,
# operation_id dedup/conflict, missing task, outsider isolation, and CLI commands.
cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)
W=$(mktemp -d)
PORT=$((41200 + $$ % 1000))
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
has() { [ "$(grep -cF -- "$2" "$W/$1.out")" -eq "${3:-1}" ]; }

"$ROOT/server/server" -p "$PORT" -D "$DB" -l "$W/server.log" -f "$W/storage" > "$W/server.out" 2>&1 &
SERVER_PID=$!
sleep 0.4

cat > "$W/seed.in" <<'EOF'
{"kind":"REQ","id":1,"type":"REGISTER","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":2,"type":"REGISTER","data":{"username":"bob","password":"bobpass12"}}
{"kind":"REQ","id":3,"type":"REGISTER","data":{"username":"carol","password":"carolpass1"}}
{"kind":"REQ","id":4,"type":"LOGIN","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":5,"type":"CREATE_PROJECT","data":{"name":"Comments Proj","operation_id":"10000000-0000-4000-8000-000000000001"}}
{"kind":"REQ","id":6,"type":"INVITE_MEMBER","data":{"project_id":1,"user_id":2,"operation_id":"10000000-0000-4000-8000-000000000002"}}
{"kind":"REQ","id":7,"type":"CREATE_TASK","data":{"project_id":1,"title":"Review PR","operation_id":"10000000-0000-4000-8000-000000000003"}}
EOF
"$ROOT/tools/rawclient" -p "$PORT" -t 300 < "$W/seed.in" > "$W/seed.out" 2>&1
printf '{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"bob","password":"bobpass12"}}\n{"kind":"REQ","id":2,"type":"RESPOND_INVITE","data":{"invitation_id":1,"accept":true,"operation_id":"10000000-0000-4000-8000-000000000004"}}\n' \
    | "$ROOT/tools/rawclient" -p "$PORT" -t 300 > "$W/bob_join.out" 2>&1

OP=31000000-0000-4000-8000-000000000001
cat > "$W/alice.in" <<EOF
!sleep 200
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":2,"type":"ADD_COMMENT","data":{"task_id":1,"text":"First comment","operation_id":"$OP"}}
{"kind":"REQ","id":3,"type":"ADD_COMMENT","data":{"task_id":1,"text":"First comment","operation_id":"$OP"}}
{"kind":"REQ","id":4,"type":"ADD_COMMENT","data":{"task_id":1,"text":"Edited text","operation_id":"$OP"}}
{"kind":"REQ","id":5,"type":"ADD_COMMENT","data":{"task_id":99,"text":"Missing task","operation_id":"31000000-0000-4000-8000-000000000002"}}
{"kind":"REQ","id":6,"type":"ADD_COMMENT","data":{"task_id":1,"text":"","operation_id":"31000000-0000-4000-8000-000000000003"}}
!sleep 500
{"kind":"REQ","id":7,"type":"GET_COMMENTS","data":{"task_id":1}}
EOF
cat > "$W/bob.in" <<'EOF'
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"bob","password":"bobpass12"}}
EOF
cat > "$W/carol.in" <<'EOF'
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"carol","password":"carolpass1"}}
!sleep 400
{"kind":"REQ","id":2,"type":"ADD_COMMENT","data":{"task_id":1,"text":"Sneak","operation_id":"31000000-0000-4000-8000-000000000004"}}
{"kind":"REQ","id":3,"type":"GET_COMMENTS","data":{"task_id":1}}
EOF

"$ROOT/tools/rawclient" -p "$PORT" -t 1000 < "$W/bob.in" > "$W/bob.out" 2>&1 &
B=$!
"$ROOT/tools/rawclient" -p "$PORT" -t 1000 < "$W/carol.in" > "$W/carol.out" 2>&1 &
C=$!
"$ROOT/tools/rawclient" -p "$PORT" -t 500 < "$W/alice.in" > "$W/alice.out" 2>&1
wait $B $C

check "ADD_COMMENT -> comment_id 1" has alice '"id":2,"status":"OK","data":{"comment_id":1,'
check "ADD_COMMENT duplicate operation_id -> cached comment_id 1, one DB row" sh -c "
    grep -qF '\"id\":3,\"status\":\"OK\",\"data\":{\"comment_id\":1,' '$W/alice.out' &&
    [ \"\$(sqlite3 '$DB' 'SELECT COUNT(*) FROM comments')\" -eq 1 ]"
check "ADD_COMMENT same operation_id different text -> IDEMPOTENCY_CONFLICT" has alice '"id":4,"status":"ERROR","error":{"code":"IDEMPOTENCY_CONFLICT"'
check "ADD_COMMENT on missing task -> NOT_FOUND" has alice '"id":5,"status":"ERROR","error":{"code":"NOT_FOUND"'
check "ADD_COMMENT empty text -> INVALID_REQUEST" has alice '"id":6,"status":"ERROR","error":{"code":"INVALID_REQUEST"'
check "bob receives COMMENT_ADDED once" has bob '"kind":"EVENT","type":"COMMENT_ADDED","data":{"project_id":1,"task_id":1,"comment":{"comment_id":1,' 1
check "GET_COMMENTS returns comment 1" has alice '"id":7,"status":"OK","data":{"task_id":1,"comments":[{"comment_id":1,"task_id":1,"author_id":1,"author":"alice","text":"First comment"'
check "non-member ADD_COMMENT -> PERMISSION_DENIED" has carol '"id":2,"status":"ERROR","error":{"code":"PERMISSION_DENIED"'
check "non-member GET_COMMENTS -> PERMISSION_DENIED" has carol '"id":3,"status":"ERROR","error":{"code":"PERMISSION_DENIED"'
check "outsider receives 0 comment EVENTs" has carol '"kind":"EVENT"' 0

(echo "login alice alicepass1"; sleep 0.2; echo "comment 1 CLI comment"; sleep 0.2; echo "comments 1"; sleep 0.3; echo "quit") \
    | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/cli_a.out" 2>&1 &
CA=$!
(echo "login bob bobpass12"; sleep 0.9; echo "quit") | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/cli_b.out" 2>&1 &
CB=$!
wait $CA $CB
check "client CLI comment and comments commands work end-to-end" sh -c "
    grep -qF 'ADD_COMMENT #' '$W/cli_a.out' &&
    grep -qF 'GET_COMMENTS #' '$W/cli_a.out' &&
    grep -qF 'CLI comment' '$W/cli_b.out'"

[ $fail -eq 0 ] && echo "ALL PASS" || echo "FAILED"
exit $fail
