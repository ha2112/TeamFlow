# TeamFlow — Final Technical Report

**Course:** IT4062 – Network Programming (SoICT, HUST)  
**Team:** Trịnh Hồng Anh (20235896, HA) & Phạm Đức Cường (20235904, ĐC)  
**Main Project Report (PDF):** [TeamFlow-Report.pdf](report/TeamFlow-Report.pdf) ([LaTeX Source](report/main.tex))  
**Exhaustive Protocol Specification (PDF):** [TeamFlow-Protocol-Spec.pdf](spec/TeamFlow-Protocol-Spec.pdf) ([LaTeX Source](spec/main.tex))  
**Implementation Plan:** [PLAN.md](../PLAN.md) · **Progress Log:** [PROGRESS.md](../PROGRESS.md) · **Demo Route:** [DEMO-SCRIPT.md](demo/DEMO-SCRIPT.md)

---

## 1. Executive Summary

**TeamFlow** is a multi-user team collaboration and project-management client/server system implemented in **C11 (POSIX sockets, pthreads, SQLite 3, OpenSSL 3)**, paired with a zero-dependency **Python 3 WebSocket-to-TCP/TLS Bridge** (`tools/call_bridge.py`) and a **Jira-inspired React Web UI** (`web/`, alongside the standalone WebRTC call UI in `tools/call_ui/`).

Across milestones **M0–M5**, the system implements **39 `REQ` actions**, **20 `EVENT` pushes**, and **22 `ERROR` codes** over **11 SQLite tables** (all exhaustively specified in [TeamFlow-Protocol-Spec.pdf](spec/TeamFlow-Protocol-Spec.pdf)):
- Length-prefixed JSON wire protocol (`REQ` / `RES` / `EVENT`) with unaltered `[SEND]`/`[RECV]` frame logging on client, server, bridge, and browser wire-log drawer.
- Non-blocking `select()` I/O loop + bounded worker pool with `BUSY` backpressure and strict lock ordering.
- Accounts with PBKDF2-SHA256 (100,000 iterations) and credential-redacted persisted log files (`server.log` and bridge `--log-file`).
- Projects, owner-only invitations by `user_id` or `username`, Sprint-scoped tasks (`sprints` table), 5-stage workflow statuses (`NOT_STARTED`, `IN_PROGRESS`, `IN_REVIEW`, `PASSED`, `COMPLETED`), optimistic concurrency (`expected_version`), atomic `COMPLETE_SPRINT` / `SPRINT_COMPLETED` carry-over, and live-refreshing Gantt charts (ASCII in CLI; visual timeline in React).
- Multi-member project group chat, task comments, and private 1-to-1 Direct Messages (`direct_messages`) with `after_message_id` history pagination and client-side display deduplication.
- Separate-socket chunked file upload/download (up to 10 MiB, streaming SHA-256 verification, server-generated storage paths, expiring single-use tokens, `LOGOUT`/disconnect grant revocation, and `GET_TASK.files[]` attachment listings).
- **TLS 1.2+** across both main and file sockets (handling OpenSSL `SSL_pending()` before `select()`/`poll()`), plus optional HTTPS/WSS browser termination on the bridge.
- Client auto-reconnect with exponential backoff, automatic re-`LOGIN`, C11 CLI queued offline mutation retry, and incremental state catch-up.
- Call lifecycle, WebRTC SDP (> 64 KiB, up to 256 KiB) & ICE signaling with `target_pc_id` mesh routing, live webcam/mic or synthetic test camera calls in Chrome/Edge, and an optional Janus VideoRoom HTTP SFU adapter (`-S` + `docker-compose.yml`).

All **14 automated test suites (239 checks)** pass with **0 compiler warnings** under `-std=c11 -Wall -Wextra -O2 -g`.

---

## 2. System Architecture & Module Layout

```
  CLI Client (C11)                                 ┌──────────── TeamFlow Server (C11) ────────────┐
  client/{main,conn,render,cli,gantt,transfer}.c   │ I/O Thread: accept() + select() + SSL_pending │
    ├── Main TCP/TLS socket (REQ/RES/EVENT) ──────▶│   Per-connection recv FrameBuf (4B + JSON)    │
    └── File TCP/TLS socket (BIND_*, FILE_CHUNK) ─▶│   Bounded Job Queue (BUSY when full)          │
                                                   │ Worker Pool (N pthreads, 1 job/conn in flight)│
  React Web UI (web/) / Call UI (tools/call_ui/)   │   dispatch.c -> h_{auth,project,task,chat,    │
    ├── WebRTC Media (DTLS-SRTP / UDP P2P/SFU)     │                 comment,dm,file,call}.c       │
    └── HTTP/WS(S) ─▶ tools/call_bridge.py ───────▶│   SQLite 3 (db_lock, BEGIN IMMEDIATE)         │
                      (1 TCP/TLS conn per WS,      │   sfu.c (optional HTTP -> Janus VideoRoom)    │
                       separate main & file socks) │   log.c (redacted server.log)                 │
                                                   └───────────────────────────────────────────────┘
```

### Codebase Responsibilities

| Layer | Files | Responsibility |
| --- | --- | --- |
| **Shared (`common/`)** | `protocol.h`, `frame.[ch]`, `util.[ch]`, `tls.[ch]`, `cJSON.[ch]` | Wire constants/limits/error codes; 4-byte BE length-prefixed framing + unaltered `[SEND]`/`[RECV]` printing; strict Base64, hex, CSPRNG tokens; OpenSSL TLS 1.2+ wrapper. |
| **Server Core (`server/`)** | `main.c`, `net.[ch]`, `conn.[ch]`, `pool.[ch]`, `session.[ch]`, `db.[ch]`, `request.[ch]`, `dispatch.[ch]`, `log.[ch]`, `password.[ch]`, `sfu.[ch]` | CLI config; `select()` I/O loop with `SSL_pending()`; refcounted connections + per-conn `send_mutex`; bounded job queue; active session registry & push; SQLite transactions; UTF-8/JSON validation & routing; password-redacted file logging; PBKDF2-SHA256; Janus VideoRoom HTTP client. |
| **Server Handlers (`server/`)** | `h_auth.c`, `h_project.c`, `h_task.c`, `h_chat.c`, `h_comment.c`, `h_dm.c`, `h_file.c`, `h_call.c`, `handlers.h` | Single-responsibility handlers for auth, projects/invitations (by `user_id` or `username`), Sprint-scoped tasks & `COMPLETE_SPRINT`, group chat, task comments, 1-to-1 DMs, separate-socket file transfer, and calls/WebRTC signaling. |
| **Modular CLI Client (`client/`)** | `main.c`, `conn.[ch]`, `render.[ch]`, `cli.[ch]`, `gantt.[ch]`, `transfer.[ch]` | Argument parsing; TLS/plaintext transport + pending table + PING/reconnect/offline-retry/catch-up; RES/EVENT display & dedup; CLI parser; task cache + live-refreshing ASCII Gantt; background file-socket upload/download workers. |
| **React Web UI (`web/`)** | `web/src/App.jsx`, `web/src/lib/{protocol,teamflowClient,fileTransfer,sha256}.js`, `web/src/components/*` | Jira-inspired white/ocean-blue SPA (`make web` → `web/dist`): Sprint list with 5 statuses & Complete Sprint, Task detail drawer (`GET_TASK.files[]`, comments, separate-socket WS file transfer), visual Gantt timeline, left/right-aligned Group Chat & 1-to-1 DM, WebRTC calls, and M1/M2 live wire protocol log drawer. |
| **Tools & Deploy** | `tools/rawclient.c`, `tools/call_bridge.py`, `tools/call_ui/*`, `docker-compose.yml` | Raw framing tester (`!split`, `!pair`, `!flood`, `!len`); stdlib HTTP/HTTPS + RFC 6455 WS/WSS ↔ TeamFlow TCP/TLS bridge (serves `web/dist`, emits M1/M2 frame logs); legacy WebRTC mesh UI; optional Janus VideoRoom container. |
| **Database** | `schema.sql` | 11 SQLite tables and 8 indexes with foreign keys, `CHECK` constraints, `UNIQUE` indexes (`users`, `projects`, `memberships`, `invitations`, `sprints`, `tasks`, `chat_messages`, `direct_messages`, `comments`, `files`, `call_sessions`). |
| **Final Report (`docs/report/`)** | `main.tex`, `assets/soict_logo.png`, `TeamFlow-Report.pdf` | 13-page streamlined, visual-first HUST SoICT IT4062 final project report (8 TikZ diagrams, 3 summary tables, 3 code/trace listings; organized around the 6 progressive architectural layers from Abstract through Verification, Team Contributions, and References). |
| **Formal Spec (`docs/spec/`)** | `main.tex`, `chapters/01_*.tex`–`11_*.tex`, `TeamFlow-Protocol-Spec.pdf` | 56-page Overleaf-ready RFC-style LaTeX specification + compiled A4 PDF exhaustively documenting all 39 `REQ`, 20 `EVENT`, 22 `ERROR`, 11 SQLite tables, and 5 TikZ architecture/sequence/FSM diagrams. |

---

## 3. Wire Protocol, Framing & Wire Log Proof

Defined in [common/protocol.h](../common/protocol.h) and encoded/decoded in [common/frame.c](../common/frame.c):

- **Frame format:** `[4-byte big-endian uint32 length N][N bytes strict UTF-8 JSON]`.
- **Size bounds:** `1 <= N <= 64 KiB` (`TF_FRAME_NORMAL_MAX`) for normal requests; up to `256 KiB` (`TF_FRAME_HARD_MAX`) specifically permitted for `RTC_DESCRIPTION` SDP payloads (`server/dispatch.c`). `N = 0` or `N > 256 KiB` is rejected before reading the body (`PROTOCOL_ERROR` / `MESSAGE_TOO_LARGE` + close).
- **Envelopes:**
  - `REQ`: `{"kind":"REQ","id":<1..2^53-1>,"type":"<ACTION>","data":{...}}`
  - `RES`: `{"kind":"RES","id":<same>,"status":"OK","data":{...}}` or `{"status":"ERROR","error":{"code":"...","message":"..."}}`
  - `EVENT`: `{"kind":"EVENT","type":"<EVENT_NAME>","data":{...}}`
- **Message printing & redaction rule:** `common/frame.c` prints `[SEND fd=N len=M] <raw JSON>` immediately before transmitting and `[RECV fd=N len=M] <raw JSON>` immediately upon framing a complete payload, with zero truncation or rewriting. Meanwhile `server/log.c` (and `tools/call_bridge.py --log-file`) redacts `"password":"***"` while preserving the exact wire `len=`:

```text
# Console stdout (byte-identical raw wire JSON on both peers — common/frame.c):
[SEND fd=5 len=83] {"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"alice","password":"alicepass1"}}
[RECV fd=5 len=65] {"kind":"RES","id":1,"status":"OK","data":{"user_id":1,"username":"alice"}}

# Persisted server.log (UTC millisecond timestamps + redacted password — server/log.c):
2026-12-28T10:00:01.142Z RECV conn#1 len=83 {"kind":"REQ","id":1,"type":"LOGIN","data":{"username":"alice","password":"***"}}
2026-12-28T10:00:01.168Z conn#1 logged in as user 1
2026-12-28T10:00:01.169Z SEND conn#1 len=65 {"kind":"RES","id":1,"status":"OK","data":{"user_id":1,"username":"alice"}}
```

- **Error & connection policy (`server/dispatch.c`):**
  - Framing errors, invalid UTF-8, invalid JSON, missing/invalid `kind` or `id`, or oversized frames → best-effort `EVENT PROTOCOL_ERROR` and close connection (`MESSAGE_TOO_LARGE` / `PROTOCOL_ERROR`).
  - Application errors (`UNKNOWN_TYPE`, `INVALID_REQUEST`, `NOT_LOGGED_IN`, `PERMISSION_DENIED`, `NOT_FOUND`, `USERNAME_TAKEN`, `INVALID_CREDENTIALS`, `INVALID_STATUS`, `VERSION_CONFLICT`, `INVITATION_NOT_PENDING`, `FILE_TOO_LARGE`, `QUOTA_EXCEEDED`, `INVALID_CHUNK`, `UPLOAD_INCOMPLETE`, `TRANSFER_EXPIRED`, `CALL_NOT_ACTIVE`, `INVALID_SIGNAL`, `SFU_UNAVAILABLE`, `BUSY`, `INTERNAL_ERROR`) → `RES ERROR` while keeping the connection open.

---

## 4. Concurrency, Database Consistency & Reliability

1. **I/O & Threading (`server/net.c`, `server/pool.c`, `server/conn.c`):**
   - One I/O thread runs `select()` over the listen socket, a non-blocking wakeup pipe (`net_wake()`), and non-busy client sockets.
   - At most **one job is in flight per connection** (`c->busy`) to preserve per-client ordering while allowing different connections to execute in parallel across the worker pool (default 8 workers, queue capacity 256).
   - **Fixed lock hierarchy** prevents deadlocks: `db_lock` → `transfer_mutex` / `call_mutex`; `sessions_mutex` is never held during socket I/O (recipients are copied with `conn_ref()` and pushed after unlock).
   - Every connection write is serialized by `conn->send_mutex` so frame headers and bodies never interleave.
2. **Transactions & Commit-Before-Notify (`server/request.c`, `server/dispatch.c`):**
   - Every handler runs inside a single SQLite `BEGIN IMMEDIATE` transaction (`req_begin`/`req_end`), ensuring atomic state updates.
   - Only after `COMMIT` succeeds does `dispatch.c` send `RES OK` to the requester and push `EVENT`s to other authorized sessions.
   - For external SFU HTTP calls (`h_create_call`), `req_abort()` explicitly rolls back the pre-check transaction before network I/O so `db_lock` is never held across remote HTTP calls.
3. **Optimistic Concurrency & Sprint Carry-Over (`server/h_task.c`):**
   - Task mutations (`SET_TASK_STATUS`, `UPDATE_TASK`) enforce `expected_version`, incrementing `version` atomically and returning `VERSION_CONFLICT` on stale updates.
   - `COMPLETE_SPRINT` atomically closes Sprint *N*, creates Sprint *N*+1, archives `COMPLETED` tasks in Sprint *N*, carries unfinished tasks (`NOT_STARTED`, `IN_PROGRESS`, `IN_REVIEW`, `PASSED`) forward with `version = version + 1`, and pushes `SPRINT_COMPLETED`.
4. **Auto-Reconnect & Catch-Up (`client/conn.c`, `client/render.c`, `web/src/lib/teamflowClient.js`):**
   - Idle `PING` is sent after 30 s (`-i` in CLI); silent-server timeout (90 s, `-t` in CLI) or disconnect triggers exponential-backoff reconnect (CLI: 200 ms → 5 s; React: 1 s → 10 s).
   - On reconnect, both clients automatically re-`LOGIN` and execute catch-up reads (`LIST_PROJECTS`, `LIST_INVITATIONS`, `GET_TASKS`, `GET_ACTIVE_CALL`, `GET_CHAT_HISTORY` & `GET_DM_HISTORY` with tracked `after_message_id` cursors). The C11 CLI client additionally queues offline mutating commands for automatic retry right after re-`LOGIN`.

---

## 5. Separate-Socket File Transfer

Implemented in [server/h_file.c](../server/h_file.c), [client/transfer.c](../client/transfer.c), and [web/src/lib/fileTransfer.js](../web/src/lib/fileTransfer.js):
- **Non-blocking main session:** `UPLOAD_FILE` / `DOWNLOAD_FILE` authorize membership on the main socket and mint a short-lived 128-bit CSPRNG token (default TTL 60 s, configurable via `-T`). Both the C11 CLI and React Web UI (via a dedicated `/ws` connection to `call_bridge.py`) open a **separate TCP/TLS file socket** on port `3000` and bind it via `BIND_TRANSFER` / `BIND_DOWNLOAD`.
- **Integrity & limits:** 32 KiB raw chunks (`TF_CHUNK_RAW_MAX`) strictly Base64-encoded (`common/util.c`), max file size 10 MiB (`TF_FILE_MAX`), streaming SHA-256 computed on both client and server (`EVP_MD_CTX` / WebCrypto), atomic rename from `.part` to final file on `FINISH_UPLOAD`, and task attachment listings exposed in `GET_TASK.files[]`.
- **Security:** Client-supplied `file_name` is stored only as DB metadata; on-disk paths are strictly server-generated (`<storage_dir>/file_<id>_<rand>.bin`), neutralizing `../` path traversal. Pending grants are immediately revoked on `LOGOUT` or main-socket disconnect (`file_revoke_session`, `file_on_conn_close`).

---

## 6. Security: Passwords, TLS 1.2+ & Access Control

- **Password storage (`server/password.c`):** PBKDF2-HMAC-SHA256 with 100,000 iterations and 16-byte CSPRNG salt (`pbkdf2_sha256$100000$<salt>$<hash>`), verified via constant-time comparison (`CRYPTO_memcmp`).
- **TLS 1.2+ (`common/tls.c`, `server/net.c`, `client/conn.c`, `client/transfer.c`):**
  - Enabled on server with `-C cert.pem -K key.pem`; on client and bridge with `--tls [--ca cert.pem | --insecure]` (plus optional HTTPS/WSS browser serving via `--cert`/`--key`).
  - Accepted/connected TLS sockets switch to `O_NONBLOCK`; all `SSL_read`/`SSL_write`/`SSL_pending` calls on a socket are serialized under one mutex so I/O and worker threads never race on a shared `SSL *`.
  - Both server `select()` and client `poll()` check `tls_pending(ssl) > 0` before sleeping, preventing stalled frames when multiple protocol frames arrive inside one TLS record.
- **Access control (`tests/test_acl.sh`):** Verified across all **32 protected main-socket actions** (30 `NEED_LOGIN` + 2 `UPLOAD_OR_MAIN`) for unauthenticated guests (`NOT_LOGGED_IN`), non-member outsiders (`PERMISSION_DENIED` / `NOT_FOUND`, zero leaked rows, zero leaked `EVENT`s), and non-owner project members on owner-only actions (`INVITE_MEMBER`, `END_CALL`).

---

## 7. WebRTC Video Calls, Signaling & React Web UI

Implemented in [server/h_call.c](../server/h_call.c), [server/sfu.c](../server/sfu.c), [tools/call_bridge.py](../tools/call_bridge.py), [web/](../web/), and [tools/call_ui/](../tools/call_ui/):
- **Call control & signaling:** `CREATE_CALL` (single active call per project), `JOIN_CALL`, `LEAVE_CALL`, `END_CALL` (project owner only), `GET_ACTIVE_CALL`, `RTC_DESCRIPTION` (supports > 64 KiB SDP up to 256 KiB), and `ICE_CANDIDATE` (supports both candidate objects and `null` end-of-candidates). Disconnected/logged-out participants are automatically detached (`call_on_conn_leave`) with `PARTICIPANT_LEFT` pushed to peers.
- **Browser WebSocket bridge & React SPA (`tools/call_bridge.py` + `web/`):** A pure Python 3 stdlib HTTP/HTTPS + RFC 6455 WS/WSS bridge serves `web/dist` (falling back to `tools/call_ui/`) and opens one dedicated TCP/TLS socket to `server/server` per browser WebSocket. The React workspace integrates Sprints, Task Drawer with separate-socket attachments, Gantt timeline, Chat/DM, glare-free WebRTC mesh video calls (real webcam/mic or **Synthetic Test Camera**), and a live M1/M2 Wire Protocol Log Console.
- **Optional Janus SFU (`server/sfu.c`, `docker-compose.yml`):** Passing `-S http://127.0.0.1:8088/janus` creates/destroys real Janus VideoRoom rooms via HTTP and cleanly rolls back with `SFU_UNAVAILABLE` if the SFU is unreachable.

---

## 8. Verification & Test Matrix

Environment verified: **Linux (WSL2, GCC 15.2.0, SQLite 3.46.1, OpenSSL 3.5.5, Node.js, Python 3)**.  
Build command: `make clean && make && make web` → **0 compiler warnings**.  
Memory/UB check: integrated codebase previously verified under `-fsanitize=address,undefined` with 0 sanitizer errors.

| # | Test Suite | Checks | Scope Verified |
| --- | --- | :---: | --- |
| 1 | `tests/test_schema.sh` | 12 | SQLite constraints: non-member assignee, dates, task status, duplicates, 10 MiB file cap, self-DM check |
| 2 | `tests/test_frame` | 15 | Incremental decode: split header/body, coalesced frames, 1-byte feed, 0 / 256 KiB+1 rejection, byte-identical `[RECV]` |
| 3 | `tests/test_net.sh` | 23 | `PING`, byte-identical console frames, error policies, 2000-frame flood isolation (< 0.5 s), `kill -9` cleanup, `BUSY` queue limit |
| 4 | `tests/test_m2.sh` | 50 | Auth + PBKDF2 + log redaction, projects/invites/events, tasks + `VERSION_CONFLICT`, CLI workflow |
| 5 | `tests/test_m3_chat.sh` | 11 | 3-member group chat broadcast, `after_message_id`, outsider isolation, CLI `chat`/`history` |
| 6 | `tests/test_m3_comments.sh` | 9 | Task comments, `COMMENT_ADDED` push, missing task `NOT_FOUND`, ACL, CLI `comment`/`comments` |
| 7 | `tests/test_m3_dm.sh` | 11 | 2-way 1-to-1 DM, `after_message_id`, self-DM/unknown user, strict 3rd-party privacy isolation, CLI `dm`/`dmhistory` |
| 8 | `tests/test_m3_gantt.sh` | 4 | ASCII Gantt date range & `.`/`=`/`#` status rendering, live auto-refresh on `TASK_UPDATED`, `gantt off` |
| 9 | `tests/test_m3_file.sh` | 23 | 10 MiB & 0-byte SHA-256 round-trip, concurrent `GET_TASKS` (< 1 s) during upload, `../` path defense, bad chunk/Base64/size, `CANCEL_UPLOAD`, `LOGOUT` revocation, `-T 1` expiry |
| 10 | `tests/test_m4_calls.sh` | 19 | Call lifecycle, > 64 KiB SDP relay, ICE object/null relay, `INVALID_SIGNAL`, abrupt disconnect auto-leave, `CALL_NOT_ACTIVE`, mock Janus SFU create/destroy & `SFU_UNAVAILABLE` |
| 11 | `tests/test_m4_bridge.sh` | 19 | React SPA & `/health`, `INVITE_MEMBER` by username, 5-stage sprint carry-over, separate-socket WS upload/download + `GET_TASK.files[]`, WS Ping/Pong, > 64 KiB SDP/ICE routing, redacted `--log-file`, HTTPS/WSS → TLS |
| 12 | `tests/test_m4_tls.sh` | 6 | `openssl s_client`, auth/chat + 1 MiB file transfer over TLS, wire-capture proxy (0 plaintext), untrusted CA rejection, `--insecure`, 5-frame pipelined `SSL_pending()` |
| 13 | `tests/test_m4_reconnect.sh` | 5 | Server kill+restart auto-reconnect, automatic re-`LOGIN`, queued offline mutation retry, `after_message_id` catch-up, silent-server PING timeout (`-i 1 -t 3`) |
| 14 | `tests/test_acl.sh` | 32 | Full ACL sweep: 32 protected guest actions, outsider checks (0 leaks, 0 `EVENT`s), non-owner `INVITE_MEMBER` & `END_CALL` |
| **Total** | **`make test`** | **239** | **All 239 / 239 checks PASS** |

---

## 9. Implemented vs Planned & Known Limitations

| Area | Status | Notes |
| --- | --- | --- |
| Core networking, M0–M3, TLS, Reconnect, ACL, Calls & Signaling | **Implemented & verified** | Matches `Network prog.pdf` slides 15–43; also adds 1-to-1 private DM (`SEND_DM`/`GET_DM_HISTORY`), Sprint workflow (`COMPLETE_SPRINT` + 5 task statuses), and `INVITE_MEMBER` by `username` beyond the original baseline. |
| React Web UI & Formal LaTeX Spec | **Implemented & compiled** | Full Jira-inspired React SPA (`web/`) served via `tools/call_bridge.py` with M1/M2 live wire logs; 56-page compiled A4 specification PDF at [docs/spec/TeamFlow-Protocol-Spec.pdf](spec/TeamFlow-Protocol-Spec.pdf). |
| Idempotency Simplification | **Deliberate simplification** | Removed `operations` table / `operation_id` UUID / `IDEMPOTENCY_CONFLICT` to keep the codebase lean; task updates remain protected by `expected_version`, and reconnect catch-up deduplicates display via `after_message_id`. |
| WebRTC Media Client (D1) | **Implemented via browser bridge** | Replaced GStreamer `tf-call` C binary with stdlib `tools/call_bridge.py` + `web/` (and `tools/call_ui/`) so Chrome/Edge handles webcam/mic/VP8/DTLS-SRTP reliably on Windows, macOS, and Linux without native GStreamer builds. Optional Janus SFU supported via `docker-compose.yml` + `-S`. |
| Cross-OS Verification (D4) | **Linux verified; macOS re-run pending** | M0–M2 were verified on macOS; M3–M5 were verified on Linux (GCC 15 / OpenSSL 3.5). Code uses POSIX APIs and `pkg-config`, and should be re-run with `make clean && make && make test` on macOS before the final presentation. |
| Campus Wi-Fi Client Isolation | **Operational workaround** | Campus Wi-Fi blocks direct laptop-to-laptop traffic; use a phone hotspot for 2-machine demos or the single-laptop multi-terminal + multi-tab fallback documented in [DEMO-SCRIPT.md](demo/DEMO-SCRIPT.md). |
