#!/bin/sh
# Runs each demo scenario against a fresh server and saves the consoles unchanged.
# Output: docs/demo/captures/<scenario>-client.txt and <scenario>-server.txt
cd "$(dirname "$0")/../.." || exit 1
ROOT=$(pwd)
OUT=docs/demo/captures
PORT=3000
mkdir -p "$OUT"
rm -f "$OUT"/*.txt "$OUT"/*.db

# start_server <scenario> [server options]: fresh server so conn/fd numbers start clean
start_server() {
    name=$1
    shift
    rm -f "$OUT/$name.db"
    "$ROOT/server/server" -p "$PORT" -D "$OUT/$name.db" -l "$OUT/$name-server.log" "$@" > "$OUT/$name-server.txt" 2>&1 &
    SERVER_PID=$!
    sleep 0.5
}
stop_server() {
    sleep 0.3
    kill "$SERVER_PID"
    wait "$SERVER_PID" 2>/dev/null
}
raw() { "$ROOT/tools/rawclient" -p "$PORT" -t "${2:-300}" > "$OUT/$1-client.txt" 2>&1; }

# 1. PING with the real client
start_server ping
printf 'ping\nquit\n' | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$OUT/ping-client.txt" 2>&1
stop_server

# 2. Framing: one frame sent byte by byte, then two frames in one send()
start_server framing
printf '%s\n%s\n' \
    '!split {"kind":"REQ","id":2,"type":"PING","data":{}}' \
    '!pair {"kind":"REQ","id":3,"type":"PING","data":{}}' | raw framing
stop_server

# 3. Errors that keep the connection
start_server keep
printf '%s\n%s\n%s\n' \
    '{"kind":"REQ","id":4,"type":"NOPE","data":{}}' \
    '{"kind":"REQ","id":5,"type":"PING"}' \
    '{"kind":"REQ","id":6,"type":"PING","data":{}}' | raw keep
stop_server

# 4. Errors that close the connection
start_server close
echo '{oops' | raw close
echo '!len 300000 x' | raw close2
stop_server

# 5. Bounded pool: 1 worker, queue of 1, each job takes 300 ms, 3 clients at once
start_server busy -w 1 -q 1 -d 300
PIDS=""
for i in 1 2 3; do
    echo "{\"kind\":\"REQ\",\"id\":$i,\"type\":\"PING\",\"data\":{}}" |
        "$ROOT/tools/rawclient" -p "$PORT" -t 1500 > "$OUT/busy$i-client.txt" 2>&1 &
    PIDS="$PIDS $!"
done
wait $PIDS
stop_server

# 6. Client killed: server closes and frees the connection
start_server cleanup
printf '!sleep 5000\n' | "$ROOT/tools/rawclient" -p "$PORT" > /dev/null 2>&1 &
K=$!
sleep 0.3
kill -9 $K
wait $K 2>/dev/null
stop_server

# 7. M2 accounts: guest request, register, duplicate, wrong password, login
start_server auth
cat <<'EOF' | raw auth
{"kind":"REQ","id":1,"type":"LIST_PROJECTS","data":{}}
{"kind":"REQ","id":2,"type":"REGISTER","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":3,"type":"REGISTER","data":{"username":"alice","password":"otherpass1"}}
{"kind":"REQ","id":4,"type":"LOGIN","data":{"username":"alice","password":"wrongpass1"}}
{"kind":"REQ","id":5,"type":"LOGIN","data":{"username":"alice","password":"alicepass1"}}
EOF
stop_server

# Silent setup for scenarios 8 and 9: register alice (id 1) and bob (id 2)
setup_users() {
    cat <<'EOF' | "$ROOT/tools/rawclient" -p "$PORT" > /dev/null 2>&1
{"kind":"REQ","id":1,"type":"REGISTER","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":2,"type":"REGISTER","data":{"username":"bob","password":"bobpass123"}}
EOF
}

# 8. M2 projects: alice creates a project and invites bob; bob gets the push and accepts
start_server project
setup_users
cat <<'EOF' | raw project-bob 1200 &
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"bob","password":"bobpass123"}}
!sleep 800
{"kind":"REQ","id":2,"type":"RESPOND_INVITE","data":{"invitation_id":1,"accept":true,"operation_id":"22222222-2222-4222-8222-000000000001"}}
{"kind":"REQ","id":3,"type":"INVITE_MEMBER","data":{"project_id":1,"user_id":1,"operation_id":"22222222-2222-4222-8222-000000000002"}}
EOF
B=$!
cat <<'EOF' | raw project-alice 1500
!sleep 200
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":2,"type":"CREATE_PROJECT","data":{"name":"TeamFlow demo","operation_id":"11111111-1111-4111-8111-000000000001"}}
{"kind":"REQ","id":3,"type":"INVITE_MEMBER","data":{"project_id":1,"user_id":2,"operation_id":"11111111-1111-4111-8111-000000000002"}}
EOF
wait $B
stop_server

# 9. M2 tasks: alice creates a task for bob, bob moves it, alice's stale update is refused
start_server tasks
setup_users
cat <<'EOF' | "$ROOT/tools/rawclient" -p "$PORT" -t 300 > /dev/null 2>&1
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":2,"type":"CREATE_PROJECT","data":{"name":"TeamFlow demo","operation_id":"11111111-1111-4111-8111-000000000001"}}
{"kind":"REQ","id":3,"type":"INVITE_MEMBER","data":{"project_id":1,"user_id":2,"operation_id":"11111111-1111-4111-8111-000000000002"}}
EOF
cat <<'EOF' | "$ROOT/tools/rawclient" -p "$PORT" -t 300 > /dev/null 2>&1
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"bob","password":"bobpass123"}}
{"kind":"REQ","id":2,"type":"RESPOND_INVITE","data":{"invitation_id":1,"accept":true,"operation_id":"22222222-2222-4222-8222-000000000001"}}
EOF
cat <<'EOF' | raw tasks-bob 1200 &
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"bob","password":"bobpass123"}}
!sleep 800
{"kind":"REQ","id":2,"type":"SET_TASK_STATUS","data":{"task_id":1,"status":"IN_PROGRESS","expected_version":1,"operation_id":"22222222-2222-4222-8222-000000000003"}}
EOF
B=$!
cat <<'EOF' | raw tasks-alice 1500
!sleep 200
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":2,"type":"CREATE_TASK","data":{"project_id":1,"title":"Write protocol","assignee_id":2,"due_date":"2026-12-20","operation_id":"11111111-1111-4111-8111-000000000003"}}
!sleep 1000
{"kind":"REQ","id":3,"type":"SET_TASK_STATUS","data":{"task_id":1,"status":"COMPLETED","expected_version":1,"operation_id":"11111111-1111-4111-8111-000000000004"}}
EOF
wait $B
stop_server

ls "$OUT"
