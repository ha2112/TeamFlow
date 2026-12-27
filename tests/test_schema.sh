#!/bin/sh
# Loads schema.sql into a fresh in-memory DB and checks the model rules from slide 12.
cd "$(dirname "$0")/.." || exit 1

fail=0
T=2026-12-08T00:00:00Z

# Seed: alice owns project 1, bob is a member, carol is not.
SEED="$(cat schema.sql)
INSERT INTO users VALUES (1,'alice','h','$T'),(2,'bob','h','$T'),(3,'carol','h','$T');
INSERT INTO projects VALUES (1,'P',1,'$T');
INSERT INTO memberships VALUES (1,1,'OWNER'),(2,1,'MEMBER');"

# expect <ok|fail> <description> <sql>
expect() {
    if printf '%s\n%s\n' "$SEED" "$3" | sqlite3 -bail :memory: >/dev/null 2>&1; then got=ok; else got=fail; fi
    if [ "$got" = "$1" ]; then echo "PASS $2"; else echo "FAIL $2 (expected $1, got $got)"; fail=1; fi
}

expect ok   "schema loads and seed inserts" "SELECT 1;"
expect ok   "task assigned to member" \
    "INSERT INTO tasks(project_id,title,assignee_id,created_at) VALUES (1,'t',2,'$T');"
expect fail "task assigned to non-member" \
    "INSERT INTO tasks(project_id,title,assignee_id,created_at) VALUES (1,'t',3,'$T');"
expect ok   "unassigned task" \
    "INSERT INTO tasks(project_id,title,created_at) VALUES (1,'t','$T');"
expect fail "start_date after due_date" \
    "INSERT INTO tasks(project_id,title,start_date,due_date,created_at) VALUES (1,'t','2026-12-10','2026-12-01','$T');"
expect fail "unknown task status" \
    "INSERT INTO tasks(project_id,title,status,created_at) VALUES (1,'t','DONE','$T');"
expect fail "duplicate user-project membership" \
    "INSERT INTO memberships VALUES (2,1,'MEMBER');"
expect fail "duplicate username" \
    "INSERT INTO users VALUES (4,'alice','h','$T');"
expect fail "unknown invitation status" \
    "INSERT INTO invitations(project_id,inviter_id,invitee_id,status,created_at) VALUES (1,1,3,'MAYBE','$T');"
expect fail "duplicate operation_id" \
    "INSERT INTO operations VALUES ('u1',1,'SEND_CHAT','x','{}','$T'); INSERT INTO operations VALUES ('u1',1,'SEND_CHAT','x','{}','$T');"
expect fail "file over 10 MiB" \
    "INSERT INTO tasks(id,project_id,title,created_at) VALUES (9,1,'t','$T'); INSERT INTO files(task_id,name,size_bytes,sha256,uploader_id,storage_path,created_at) VALUES (9,'a',10485761,'h',1,'p','$T');"
expect ok   "direct message between two users" \
    "INSERT INTO direct_messages(sender_id,recipient_id,text,created_at) VALUES (1,2,'hi','$T');"
expect fail "direct message to self" \
    "INSERT INTO direct_messages(sender_id,recipient_id,text,created_at) VALUES (1,1,'self','$T');"

exit $fail
