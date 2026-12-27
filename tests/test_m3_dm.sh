#!/bin/sh
# M3 1-to-1 Direct Message tests: SEND_DM, GET_DM_HISTORY (after_message_id), DM_RECEIVED,
# operation_id dedup/conflict, self-DM / unknown user, strict privacy isolation, and CLI.
cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)
W=$(mktemp -d)
PORT=$((41300 + $$ % 1000))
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
{"kind":"REQ","id":5,"type":"CREATE_PROJECT","data":{"name":"Shared Proj","operation_id":"10000000-0000-4000-8000-000000000001"}}
{"kind":"REQ","id":6,"type":"INVITE_MEMBER","data":{"project_id":1,"user_id":2,"operation_id":"10000000-0000-4000-8000-000000000002"}}
{"kind":"REQ","id":7,"type":"INVITE_MEMBER","data":{"project_id":1,"user_id":3,"operation_id":"10000000-0000-4000-8000-000000000003"}}
EOF
"$ROOT/tools/rawclient" -p "$PORT" -t 300 < "$W/seed.in" > "$W/seed.out" 2>&1
printf '{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"bob","password":"bobpass12"}}\n{"kind":"REQ","id":2,"type":"RESPOND_INVITE","data":{"invitation_id":1,"accept":true,"operation_id":"10000000-0000-4000-8000-000000000004"}}\n' \
    | "$ROOT/tools/rawclient" -p "$PORT" -t 300 > "$W/bjoin.out" 2>&1
printf '{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"carol","password":"carolpass1"}}\n{"kind":"REQ","id":2,"type":"RESPOND_INVITE","data":{"invitation_id":2,"accept":true,"operation_id":"10000000-0000-4000-8000-000000000005"}}\n' \
    | "$ROOT/tools/rawclient" -p "$PORT" -t 300 > "$W/cjoin.out" 2>&1

OP_DM=81000000-0000-4000-8000-000000000001
cat > "$W/alice.in" <<EOF
!sleep 200
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":2,"type":"SEND_DM","data":{"recipient_id":2,"text":"Private DM to Bob","operation_id":"$OP_DM"}}
{"kind":"REQ","id":3,"type":"SEND_DM","data":{"recipient_id":2,"text":"Private DM to Bob","operation_id":"$OP_DM"}}
{"kind":"REQ","id":4,"type":"SEND_DM","data":{"recipient_id":2,"text":"Changed DM text","operation_id":"$OP_DM"}}
{"kind":"REQ","id":5,"type":"SEND_DM","data":{"recipient_id":1,"text":"Talk to myself","operation_id":"81000000-0000-4000-8000-000000000002"}}
{"kind":"REQ","id":6,"type":"SEND_DM","data":{"recipient_id":99,"text":"Missing user","operation_id":"81000000-0000-4000-8000-000000000003"}}
{"kind":"REQ","id":7,"type":"SEND_DM","data":{"recipient_id":2,"text":"","operation_id":"81000000-0000-4000-8000-000000000004"}}
!sleep 700
{"kind":"REQ","id":8,"type":"GET_DM_HISTORY","data":{"peer_id":2}}
{"kind":"REQ","id":9,"type":"GET_DM_HISTORY","data":{"peer_id":2,"after_message_id":1}}
EOF

cat > "$W/bob.in" <<'EOF'
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"bob","password":"bobpass12"}}
!sleep 500
{"kind":"REQ","id":2,"type":"SEND_DM","data":{"recipient_id":1,"text":"Private reply to Alice","operation_id":"82000000-0000-4000-8000-000000000001"}}
EOF

cat > "$W/carol.in" <<'EOF'
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"carol","password":"carolpass1"}}
!sleep 800
{"kind":"REQ","id":2,"type":"GET_DM_HISTORY","data":{"peer_id":1}}
{"kind":"REQ","id":3,"type":"GET_DM_HISTORY","data":{"peer_id":2}}
EOF

"$ROOT/tools/rawclient" -p "$PORT" -t 1300 < "$W/bob.in" > "$W/bob.out" 2>&1 &
B=$!
"$ROOT/tools/rawclient" -p "$PORT" -t 1300 < "$W/carol.in" > "$W/carol.out" 2>&1 &
C=$!
"$ROOT/tools/rawclient" -p "$PORT" -t 500 < "$W/alice.in" > "$W/alice.out" 2>&1
wait $B $C

check "SEND_DM -> message_id 1" has alice '"id":2,"status":"OK","data":{"message_id":1,'
check "SEND_DM duplicate operation_id -> cached message_id 1, one DB row" sh -c "
    grep -qF '\"id\":3,\"status\":\"OK\",\"data\":{\"message_id\":1,' '$W/alice.out' &&
    [ \"\$(sqlite3 '$DB' 'SELECT COUNT(*) FROM direct_messages WHERE sender_id=1')\" -eq 1 ]"
check "SEND_DM same operation_id different text -> IDEMPOTENCY_CONFLICT" has alice '"id":4,"status":"ERROR","error":{"code":"IDEMPOTENCY_CONFLICT"'
check "SEND_DM to self -> INVALID_REQUEST" has alice '"id":5,"status":"ERROR","error":{"code":"INVALID_REQUEST"'
check "SEND_DM to unknown user -> NOT_FOUND" has alice '"id":6,"status":"ERROR","error":{"code":"NOT_FOUND"'
check "SEND_DM empty text -> INVALID_REQUEST" has alice '"id":7,"status":"ERROR","error":{"code":"INVALID_REQUEST"'
check "bob receives DM_RECEIVED once from alice" has bob '"kind":"EVENT","type":"DM_RECEIVED","data":{"message":{"message_id":1,"sender_id":1,"sender":"alice","recipient_id":2,"recipient":"bob","text":"Private DM to Bob"' 1
check "alice receives DM_RECEIVED from bob's reply" has alice '"kind":"EVENT","type":"DM_RECEIVED","data":{"message":{"message_id":2,"sender_id":2,"sender":"bob","recipient_id":1,"recipient":"alice","text":"Private reply to Alice"' 1
check "DM privacy: same-project 3rd member carol receives 0 DM_RECEIVED events" has carol '"type":"DM_RECEIVED"' 0
check "GET_DM_HISTORY returns both messages between alice and bob" sh -c "
    grep -F '\"id\":8,\"status\":\"OK\"' '$W/alice.out' | grep -qF '\"message_id\":1,' &&
    grep -F '\"id\":8,\"status\":\"OK\"' '$W/alice.out' | grep -qF '\"message_id\":2,'"
check "GET_DM_HISTORY with after_message_id=1 returns only message 2" sh -c "
    grep -F '\"id\":9,\"status\":\"OK\"' '$W/alice.out' | grep -qF '\"message_id\":2,' &&
    ! grep -F '\"id\":9,\"status\":\"OK\"' '$W/alice.out' | grep -qF '\"message_id\":1,'"
check "DM privacy: carol sees empty DM history with alice and bob" sh -c "
    grep -qF '\"id\":2,\"status\":\"OK\",\"data\":{\"peer_id\":1,\"messages\":[]}' '$W/carol.out' &&
    grep -qF '\"id\":3,\"status\":\"OK\",\"data\":{\"peer_id\":2,\"messages\":[]}' '$W/carol.out'"

(echo "login alice alicepass1"; sleep 0.2; echo "dm 2 CLI private DM"; sleep 0.2; echo "dmhistory 2 2"; sleep 0.3; echo "quit") \
    | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/cli_a.out" 2>&1 &
CA=$!
(echo "login bob bobpass12"; sleep 0.9; echo "quit") | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/cli_b.out" 2>&1 &
CB=$!
wait $CA $CB
check "client CLI dm and dmhistory commands work end-to-end" sh -c "
    grep -qF 'SEND_DM #' '$W/cli_a.out' &&
    grep -qF 'GET_DM_HISTORY #' '$W/cli_a.out' &&
    grep -qF 'CLI private DM' '$W/cli_b.out'"

[ $fail -eq 0 ] && echo "ALL PASS" || echo "FAILED"
exit $fail
