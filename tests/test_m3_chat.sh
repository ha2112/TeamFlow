#!/bin/sh
# M3 group chat tests: SEND_CHAT, GET_CHAT_HISTORY (after_message_id), 3-member broadcast,
# operation_id dedup/conflict, outsider isolation, and real CLI commands.
cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)
W=$(mktemp -d)
PORT=$((41100 + $$ % 1000))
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

# Seed 4 users: project 1 members = alice (1), bob (2), dave (4); outsider = carol (3).
cat > "$W/seed.in" <<'EOF'
{"kind":"REQ","id":1,"type":"REGISTER","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":2,"type":"REGISTER","data":{"username":"bob","password":"bobpass12"}}
{"kind":"REQ","id":3,"type":"REGISTER","data":{"username":"carol","password":"carolpass1"}}
{"kind":"REQ","id":4,"type":"REGISTER","data":{"username":"dave","password":"davepass1"}}
{"kind":"REQ","id":5,"type":"LOGIN","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":6,"type":"CREATE_PROJECT","data":{"name":"Chat Group","operation_id":"10000000-0000-4000-8000-000000000001"}}
{"kind":"REQ","id":7,"type":"INVITE_MEMBER","data":{"project_id":1,"user_id":2,"operation_id":"10000000-0000-4000-8000-000000000002"}}
{"kind":"REQ","id":8,"type":"INVITE_MEMBER","data":{"project_id":1,"user_id":4,"operation_id":"10000000-0000-4000-8000-000000000003"}}
EOF
"$ROOT/tools/rawclient" -p "$PORT" -t 300 < "$W/seed.in" > "$W/seed.out" 2>&1

printf '{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"bob","password":"bobpass12"}}\n{"kind":"REQ","id":2,"type":"RESPOND_INVITE","data":{"invitation_id":1,"accept":true,"operation_id":"10000000-0000-4000-8000-000000000004"}}\n' \
    | "$ROOT/tools/rawclient" -p "$PORT" -t 300 > "$W/bob_join.out" 2>&1
printf '{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"dave","password":"davepass1"}}\n{"kind":"REQ","id":2,"type":"RESPOND_INVITE","data":{"invitation_id":2,"accept":true,"operation_id":"10000000-0000-4000-8000-000000000005"}}\n' \
    | "$ROOT/tools/rawclient" -p "$PORT" -t 300 > "$W/dave_join.out" 2>&1

OP_CHAT=30000000-0000-4000-8000-000000000001
cat > "$W/alice.in" <<EOF
!sleep 250
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":2,"type":"SEND_CHAT","data":{"project_id":1,"text":"Hello group","operation_id":"$OP_CHAT"}}
{"kind":"REQ","id":3,"type":"SEND_CHAT","data":{"project_id":1,"text":"Hello group","operation_id":"$OP_CHAT"}}
{"kind":"REQ","id":4,"type":"SEND_CHAT","data":{"project_id":1,"text":"Different text","operation_id":"$OP_CHAT"}}
{"kind":"REQ","id":5,"type":"SEND_CHAT","data":{"project_id":1,"text":"","operation_id":"30000000-0000-4000-8000-000000000002"}}
!sleep 800
{"kind":"REQ","id":6,"type":"GET_CHAT_HISTORY","data":{"project_id":1}}
{"kind":"REQ","id":7,"type":"GET_CHAT_HISTORY","data":{"project_id":1,"after_message_id":1}}
{"kind":"REQ","id":8,"type":"GET_CHAT_HISTORY","data":{"project_id":1,"after_message_id":3}}
EOF

cat > "$W/bob.in" <<'EOF'
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"bob","password":"bobpass12"}}
!sleep 550
{"kind":"REQ","id":2,"type":"SEND_CHAT","data":{"project_id":1,"text":"Hi from bob","operation_id":"40000000-0000-4000-8000-000000000001"}}
EOF

cat > "$W/dave.in" <<'EOF'
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"dave","password":"davepass1"}}
!sleep 700
{"kind":"REQ","id":2,"type":"SEND_CHAT","data":{"project_id":1,"text":"Hi from dave","operation_id":"41000000-0000-4000-8000-000000000001"}}
!sleep 300
{"kind":"REQ","id":3,"type":"GET_CHAT_HISTORY","data":{"project_id":1}}
EOF

cat > "$W/carol.in" <<'EOF'
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"carol","password":"carolpass1"}}
!sleep 600
{"kind":"REQ","id":2,"type":"SEND_CHAT","data":{"project_id":1,"text":"Outsider","operation_id":"50000000-0000-4000-8000-000000000001"}}
{"kind":"REQ","id":3,"type":"GET_CHAT_HISTORY","data":{"project_id":1}}
EOF

"$ROOT/tools/rawclient" -p "$PORT" -t 1400 < "$W/bob.in" > "$W/bob.out" 2>&1 &
B=$!
"$ROOT/tools/rawclient" -p "$PORT" -t 1400 < "$W/dave.in" > "$W/dave.out" 2>&1 &
D=$!
"$ROOT/tools/rawclient" -p "$PORT" -t 1400 < "$W/carol.in" > "$W/carol.out" 2>&1 &
C=$!
"$ROOT/tools/rawclient" -p "$PORT" -t 600 < "$W/alice.in" > "$W/alice.out" 2>&1
wait $B $D $C

check "SEND_CHAT -> message_id 1" has alice '"id":2,"status":"OK","data":{"message_id":1,'
check "SEND_CHAT duplicate operation_id -> cached message_id 1, one DB row" sh -c "
    grep -qF '\"id\":3,\"status\":\"OK\",\"data\":{\"message_id\":1,' '$W/alice.out' &&
    [ \"\$(sqlite3 '$DB' 'SELECT COUNT(*) FROM chat_messages WHERE sender_id=1')\" -eq 1 ]"
check "SEND_CHAT same operation_id different text -> IDEMPOTENCY_CONFLICT" has alice '"id":4,"status":"ERROR","error":{"code":"IDEMPOTENCY_CONFLICT"'
check "SEND_CHAT empty text -> INVALID_REQUEST" has alice '"id":5,"status":"ERROR","error":{"code":"INVALID_REQUEST"'
check "3-member broadcast: BOTH bob and dave receive alice's CHAT_MESSAGE_CREATED once" sh -c "
    [ \"\$(grep -F '\"type\":\"CHAT_MESSAGE_CREATED\"' '$W/bob.out' | grep -cF '\"text\":\"Hello group\"')\" -eq 1 ] &&
    [ \"\$(grep -F '\"type\":\"CHAT_MESSAGE_CREATED\"' '$W/dave.out' | grep -cF '\"text\":\"Hello group\"')\" -eq 1 ]"
check "3-member broadcast: BOTH alice and bob receive dave's CHAT_MESSAGE_CREATED" sh -c "
    [ \"\$(grep -F '\"type\":\"CHAT_MESSAGE_CREATED\"' '$W/alice.out' | grep -cF '\"text\":\"Hi from dave\"')\" -eq 1 ] &&
    [ \"\$(grep -F '\"type\":\"CHAT_MESSAGE_CREATED\"' '$W/bob.out' | grep -cF '\"text\":\"Hi from dave\"')\" -eq 1 ]"
check "GET_CHAT_HISTORY returns all 3 group messages" sh -c "
    grep -F '\"id\":6,\"status\":\"OK\"' '$W/alice.out' | grep -qF '\"message_id\":1,' &&
    grep -F '\"id\":6,\"status\":\"OK\"' '$W/alice.out' | grep -qF '\"message_id\":3,'"
check "GET_CHAT_HISTORY with after_message_id=1 skips message 1" sh -c "
    grep -F '\"id\":7,\"status\":\"OK\"' '$W/alice.out' | grep -qF '\"message_id\":2,' &&
    ! grep -F '\"id\":7,\"status\":\"OK\"' '$W/alice.out' | grep -qF '\"message_id\":1,'"
check "GET_CHAT_HISTORY with after_message_id=3 returns empty list" has alice '"id":8,"status":"OK","data":{"project_id":1,"messages":[]}'
check "non-member SEND_CHAT -> PERMISSION_DENIED" has carol '"id":2,"status":"ERROR","error":{"code":"PERMISSION_DENIED"'
check "non-member GET_CHAT_HISTORY -> PERMISSION_DENIED" has carol '"id":3,"status":"ERROR","error":{"code":"PERMISSION_DENIED"'
check "outsider carol receives 0 chat EVENTs" has carol '"kind":"EVENT"' 0

# Real client CLI chat & history
(echo "login alice alicepass1"; sleep 0.2; echo "chat 1 CLI group msg"; sleep 0.2; echo "history 1 3"; sleep 0.3; echo "quit") \
    | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/cli_a.out" 2>&1 &
CA=$!
(echo "login bob bobpass12"; sleep 0.9; echo "quit") | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/cli_b.out" 2>&1 &
CB=$!
wait $CA $CB
check "client CLI chat and history commands work end-to-end" sh -c "
    grep -qF 'SEND_CHAT #' '$W/cli_a.out' &&
    grep -qF 'GET_CHAT_HISTORY #' '$W/cli_a.out' &&
    grep -qF 'CLI group msg' '$W/cli_b.out'"

[ $fail -eq 0 ] && echo "ALL PASS" || echo "FAILED"
exit $fail
