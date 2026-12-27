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
OP1=11111111-1111-4111-8111-000000000001
cat > "$W/alice.in" <<EOF
!sleep 200
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"alice","password":"alicepass1"}}
{"kind":"REQ","id":2,"type":"CREATE_PROJECT","data":{"name":"TeamFlow demo","operation_id":"$OP1"}}
{"kind":"REQ","id":3,"type":"CREATE_PROJECT","data":{"name":"TeamFlow demo","operation_id":"$OP1"}}
{"kind":"REQ","id":4,"type":"CREATE_PROJECT","data":{"name":"Another name","operation_id":"$OP1"}}
{"kind":"REQ","id":5,"type":"INVITE_MEMBER","data":{"project_id":1,"user_id":2,"operation_id":"11111111-1111-4111-8111-000000000002"}}
{"kind":"REQ","id":6,"type":"CREATE_PROJECT","data":{"name":"No operation id"}}
!sleep 1500
{"kind":"REQ","id":7,"type":"CREATE_TASK","data":{"project_id":1,"title":"Write protocol","assignee_id":2,"start_date":"2026-12-01","due_date":"2026-12-10","operation_id":"11111111-1111-4111-8111-000000000003"}}
{"kind":"REQ","id":8,"type":"CREATE_TASK","data":{"project_id":1,"title":"Bad assignee","assignee_id":3,"operation_id":"11111111-1111-4111-8111-000000000004"}}
{"kind":"REQ","id":9,"type":"CREATE_TASK","data":{"project_id":1,"title":"Bad dates","start_date":"2026-12-10","due_date":"2026-12-01","operation_id":"11111111-1111-4111-8111-000000000005"}}
{"kind":"REQ","id":10,"type":"CREATE_TASK","data":{"project_id":1,"title":"Bad date","due_date":"2026-02-30","operation_id":"11111111-1111-4111-8111-000000000006"}}
!sleep 1500
{"kind":"REQ","id":11,"type":"UPDATE_TASK","data":{"task_id":1,"expected_version":2,"patch":{"title":"Write protocol spec"},"operation_id":"11111111-1111-4111-8111-000000000007"}}
{"kind":"REQ","id":12,"type":"UPDATE_TASK","data":{"task_id":1,"expected_version":3,"patch":{"status":"COMPLETED"},"operation_id":"11111111-1111-4111-8111-000000000008"}}
{"kind":"REQ","id":13,"type":"GET_TASKS","data":{"project_id":1}}
{"kind":"REQ","id":14,"type":"GET_PROJECT_MEMBERS","data":{"project_id":1}}
{"kind":"REQ","id":15,"type":"LOGOUT","data":{}}
{"kind":"REQ","id":16,"type":"LIST_PROJECTS","data":{}}
EOF
cat > "$W/bob.in" <<'EOF'
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"bob","password":"bobpass12"}}
!sleep 1000
{"kind":"REQ","id":2,"type":"LIST_INVITATIONS","data":{"status":"PENDING"}}
{"kind":"REQ","id":3,"type":"RESPOND_INVITE","data":{"invitation_id":1,"accept":true,"operation_id":"22222222-2222-4222-8222-000000000001"}}
{"kind":"REQ","id":4,"type":"RESPOND_INVITE","data":{"invitation_id":1,"accept":false,"operation_id":"22222222-2222-4222-8222-000000000002"}}
!sleep 1500
{"kind":"REQ","id":5,"type":"SET_TASK_STATUS","data":{"task_id":1,"status":"IN_PROGRESS","expected_version":1,"operation_id":"22222222-2222-4222-8222-000000000003"}}
{"kind":"REQ","id":6,"type":"SET_TASK_STATUS","data":{"task_id":1,"status":"COMPLETED","expected_version":1,"operation_id":"22222222-2222-4222-8222-000000000004"}}
{"kind":"REQ","id":7,"type":"SET_TASK_STATUS","data":{"task_id":1,"status":"DONE","expected_version":2,"operation_id":"22222222-2222-4222-8222-000000000005"}}
{"kind":"REQ","id":8,"type":"LIST_PROJECTS","data":{}}
EOF
cat > "$W/carol.in" <<'EOF'
{"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"carol","password":"carolpass1"}}
!sleep 2000
{"kind":"REQ","id":2,"type":"INVITE_MEMBER","data":{"project_id":1,"user_id":3,"operation_id":"33333333-3333-4333-8333-000000000001"}}
{"kind":"REQ","id":3,"type":"GET_TASKS","data":{"project_id":1}}
{"kind":"REQ","id":4,"type":"GET_TASK","data":{"task_id":1}}
{"kind":"REQ","id":5,"type":"SET_TASK_STATUS","data":{"task_id":1,"status":"COMPLETED","expected_version":2,"operation_id":"33333333-3333-4333-8333-000000000002"}}
{"kind":"REQ","id":6,"type":"RESPOND_INVITE","data":{"invitation_id":1,"accept":true,"operation_id":"33333333-3333-4333-8333-000000000003"}}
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
check "same operation_id again -> same result, one project" sh -c "
    grep -qF '\"id\":3,\"status\":\"OK\",\"data\":{\"project_id\":1}' '$W/alice.out' &&
    [ \"\$(sqlite3 '$DB' 'SELECT COUNT(*) FROM projects')\" -eq 1 ]"
check "same operation_id, other payload -> IDEMPOTENCY_CONFLICT" has alice '"id":4,"status":"ERROR","error":{"code":"IDEMPOTENCY_CONFLICT"'
check "mutation without operation_id -> INVALID_REQUEST" has alice '"id":6,"status":"ERROR","error":{"code":"INVALID_REQUEST"'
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
check "client: operation_id is a UUID v4" grep -qE '"operation_id":"[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}"' "$W/client.out"

[ $fail -eq 0 ] && echo "ALL PASS" || echo "FAILED"
exit $fail
