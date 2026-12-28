-- TeamFlow SQLite schema. Source: "Network prog.pdf" slides 12-13 (data model),
-- 19 (version), 20 (limits), 30 (operation_id dedup).
-- Safe to run on every server start (IF NOT EXISTS). Foreign keys are off by default
-- in SQLite: every connection must run this pragma.
PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS users (
    id            INTEGER PRIMARY KEY,
    username      TEXT    NOT NULL UNIQUE,
    password_hash TEXT    NOT NULL,          -- PBKDF2 string, never the password
    created_at    TEXT    NOT NULL           -- UTC "YYYY-MM-DDTHH:MM:SSZ"
);

CREATE TABLE IF NOT EXISTS projects (
    id         INTEGER PRIMARY KEY,
    name       TEXT    NOT NULL,
    owner_id   INTEGER NOT NULL REFERENCES users(id),
    created_at TEXT    NOT NULL
);

-- Unique user-project pair (slide 12).
-- ASSUMPTION: member_role values are not named in the design.
CREATE TABLE IF NOT EXISTS memberships (
    user_id     INTEGER NOT NULL REFERENCES users(id),
    project_id  INTEGER NOT NULL REFERENCES projects(id),
    member_role TEXT    NOT NULL CHECK (member_role IN ('OWNER', 'MEMBER')),
    PRIMARY KEY (user_id, project_id)
);

CREATE TABLE IF NOT EXISTS invitations (
    id         INTEGER PRIMARY KEY,
    project_id INTEGER NOT NULL REFERENCES projects(id),
    inviter_id INTEGER NOT NULL REFERENCES users(id),
    invitee_id INTEGER NOT NULL REFERENCES users(id),
    status     TEXT    NOT NULL DEFAULT 'PENDING'
               CHECK (status IN ('PENDING', 'ACCEPTED', 'DECLINED')),
    created_at TEXT    NOT NULL
);

CREATE TABLE IF NOT EXISTS sprints (
    id           INTEGER PRIMARY KEY,
    project_id   INTEGER NOT NULL REFERENCES projects(id),
    sprint_num   INTEGER NOT NULL CHECK (sprint_num >= 1),
    name         TEXT    NOT NULL,
    status       TEXT    NOT NULL DEFAULT 'ACTIVE'
                 CHECK (status IN ('ACTIVE', 'COMPLETED')),
    created_at   TEXT    NOT NULL,
    completed_at TEXT,
    UNIQUE (project_id, sprint_num)
);

CREATE TABLE IF NOT EXISTS tasks (
    id          INTEGER PRIMARY KEY,
    project_id  INTEGER NOT NULL REFERENCES projects(id),
    title       TEXT    NOT NULL,
    description TEXT    NOT NULL DEFAULT '',
    assignee_id INTEGER,                     -- optional (slide 23)
    status      TEXT    NOT NULL DEFAULT 'NOT_STARTED'
                CHECK (status IN ('NOT_STARTED', 'IN_PROGRESS', 'IN_REVIEW', 'PASSED', 'COMPLETED')),
    start_date  TEXT,                        -- "YYYY-MM-DD"
    due_date    TEXT,
    version     INTEGER NOT NULL DEFAULT 1,  -- incremented on every save (slide 19)
    created_at  TEXT    NOT NULL,
    sprint_num  INTEGER NOT NULL DEFAULT 1 CHECK (sprint_num >= 1),
    -- start_date <= due_date when both are set (slide 12, 20)
    CHECK (start_date IS NULL OR due_date IS NULL OR start_date <= due_date),
    -- Assignee belongs to the project (slide 12); not checked when NULL.
    FOREIGN KEY (assignee_id, project_id) REFERENCES memberships(user_id, project_id)
);

CREATE TABLE IF NOT EXISTS chat_messages (
    id         INTEGER PRIMARY KEY,          -- increasing, used by after_message_id
    project_id INTEGER NOT NULL REFERENCES projects(id),
    sender_id  INTEGER NOT NULL REFERENCES users(id),
    text       TEXT    NOT NULL,
    created_at TEXT    NOT NULL
);

-- 1-to-1 direct messages between two users.
CREATE TABLE IF NOT EXISTS direct_messages (
    id           INTEGER PRIMARY KEY,        -- increasing, used by after_message_id
    sender_id    INTEGER NOT NULL REFERENCES users(id),
    recipient_id INTEGER NOT NULL REFERENCES users(id),
    text         TEXT    NOT NULL,
    created_at   TEXT    NOT NULL,
    CHECK (sender_id != recipient_id)
);

CREATE TABLE IF NOT EXISTS comments (
    id         INTEGER PRIMARY KEY,
    task_id    INTEGER NOT NULL REFERENCES tasks(id),
    author_id  INTEGER NOT NULL REFERENCES users(id),
    text       TEXT    NOT NULL,
    created_at TEXT    NOT NULL
);

-- Metadata only; bytes live under server storage (slide 13).
CREATE TABLE IF NOT EXISTS files (
    id           INTEGER PRIMARY KEY,
    task_id      INTEGER NOT NULL REFERENCES tasks(id),
    name         TEXT    NOT NULL,           -- display name from client
    size_bytes   INTEGER NOT NULL CHECK (size_bytes BETWEEN 0 AND 10485760),
    sha256       TEXT    NOT NULL,           -- returned by DOWNLOAD_FILE (slide 27)
    uploader_id  INTEGER NOT NULL REFERENCES users(id),
    storage_path TEXT    NOT NULL UNIQUE,    -- server-generated, never client-supplied
    created_at   TEXT    NOT NULL
);

-- ASSUMPTION: status values are not named in the design.
CREATE TABLE IF NOT EXISTS call_sessions (
    id          INTEGER PRIMARY KEY,
    project_id  INTEGER NOT NULL REFERENCES projects(id),
    created_by  INTEGER NOT NULL REFERENCES users(id),
    sfu_room_id TEXT,                        -- depends on video decision D1
    status      TEXT    NOT NULL CHECK (status IN ('ACTIVE', 'ENDED')),
    created_at  TEXT    NOT NULL
);

-- Mutation dedup: written in the same transaction as the mutation (slide 30).
CREATE TABLE IF NOT EXISTS operations (
    operation_id TEXT    PRIMARY KEY,        -- client UUID
    user_id      INTEGER NOT NULL REFERENCES users(id),
    type         TEXT    NOT NULL,           -- request type, e.g. SEND_CHAT
    payload_hash TEXT    NOT NULL,           -- same id + different payload -> IDEMPOTENCY_CONFLICT
    result_json  TEXT    NOT NULL,           -- cached RES data
    created_at   TEXT    NOT NULL            -- pruned after 24 h
);

CREATE INDEX IF NOT EXISTS idx_sprints_project ON sprints(project_id, sprint_num);
CREATE INDEX IF NOT EXISTS idx_tasks_project ON tasks(project_id);
CREATE INDEX IF NOT EXISTS idx_chat_project ON chat_messages(project_id, id);
CREATE INDEX IF NOT EXISTS idx_dm_pair ON direct_messages(sender_id, recipient_id, id);
CREATE INDEX IF NOT EXISTS idx_dm_recipient ON direct_messages(recipient_id, sender_id, id);
CREATE INDEX IF NOT EXISTS idx_comments_task ON comments(task_id);
CREATE INDEX IF NOT EXISTS idx_files_task ON files(task_id);
CREATE INDEX IF NOT EXISTS idx_invitations_invitee ON invitations(invitee_id, status);
