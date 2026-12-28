# TeamFlow — Final Technical Report

**Course:** Network Programming  
**Team:** Trịnh Hồng Anh (HA) & Phạm Đức Cường (ĐC)  
**Implementation Plan:** [PLAN.md](../PLAN.md) · **Progress Log:** [PROGRESS.md](../PROGRESS.md) · **Demo Route:** [DEMO-SCRIPT.md](demo/DEMO-SCRIPT.md)

---

## 1. Executive Summary

**TeamFlow** is a multi-user team collaboration and project-management client/server system implemented in **C11 (POSIX sockets, pthreads, SQLite 3, OpenSSL 3)**, paired with a zero-dependency **WebRTC Browser Call Bridge** (`tools/call_bridge.py` + `tools/call_ui/`).

Across milestones **M0–M5**, the system implements:
- Length-prefixed JSON wire protocol (`REQ` / `RES` / `EVENT`) with unaltered `[SEND]`/`[RECV]` frame logging on both peers.
- Non-blocking `select()` I/O loop + bounded worker pool with `BUSY` backpressure and strict lock ordering.
- Accounts with PBKDF2-SHA256 (100,000 iterations) and credential-redacted server logs.
- Projects, invitations, optimistic-locked tasks (`expected_version`), client-side live-refreshing ASCII Gantt charts.
- Multi-member project group chat, task comments, and private 1-to-1 Direct Messages (`direct_messages`) with `after_message_id` history pagination and client-side display deduplication.
- Separate-socket chunked file upload/download (up to 10 MiB, streaming SHA-256 verification, server-generated storage paths, expiring single-use tokens, `LOGOUT`/disconnect grant revocation).
- **TLS 1.2+** across both main and file sockets (handling OpenSSL `SSL_pending()` before `select()`/`poll()`).
- Client auto-reconnect with exponential backoff, automatic re-`LOGIN`, queued mutation retry retaining `operation_id`, and state catch-up.
- Call lifecycle, WebRTC SDP (> 64 KiB) & ICE signaling with `target_pc_id` routing, a stdlib WebSocket-to-TCP/TLS browser bridge for real webcam/mic WebRTC calls, and an optional Janus VideoRoom HTTP SFU adapter (`-S` + `docker-compose.yml`).

All **14 automated test suites (244 checks)** pass with **0 compiler warnings** under `-std=c11 -Wall -Wextra -O2 -g`.

---

## 2. System Architecture & Module Layout

```
  CLI Client (C11)                                 ┌──────────── TeamFlow Server (C11) ────────────┐
  client/{main,conn,render,cli,gantt,transfer}.c   │ I/O Thread: accept() + select() + SSL_pending │
    ├── Main TCP/TLS socket (REQ/RES/EVENT) ──────▶│   Per-connection recv FrameBuf (4B + JSON)    │
    └── File TCP/TLS socket (BIND_*, FILE_CHUNK) ─▶│   Bounded Job Queue (BUSY when full)          │
                                                   │ Worker Pool (N pthreads, 1 job/conn in flight)│
  Browser Call Client (Chrome/Edge)                │   dispatch.c -> h_{auth,project,task,chat,    │
  tools/call_ui/{index.html,style.css,app.js}      │                 comment,dm,file,call}.c       │
    ├── WebRTC Media (DTLS-SRTP / UDP P2P/SFU)     │   SQLite 3 (db_lock, BEGIN IMMEDIATE, 24h op) │
    └── WS/WSS ─▶ tools/call_bridge.py ─▶ TCP/TLS ─┤   sfu.c (optional HTTP -> Janus VideoRoom)    │
                                                   │   log.c (redacted server.log)                 │
                                                   └───────────────────────────────────────────────┘
```

### Codebase Responsibilities

| Layer | Files | Responsibility |
| --- | --- | --- |
| **Shared (`common/`)** | `protocol.h`, `frame.[ch]`, `util.[ch]`, `tls.[ch]`, `cJSON.[ch]` | Wire constants/limits/error codes; 4-byte BE length-prefixed framing + unaltered `[SEND]`/`[RECV]` printing; strict Base64, hex, CSPRNG tokens, UUID v4; OpenSSL TLS 1.2+ wrapper. |
| **Server Core (`server/`)** | `main.c`, `net.[ch]`, `conn.[ch]`, `pool.[ch]`, `session.[ch]`, `db.[ch]`, `request.[ch]`, `dispatch.[ch]`, `log.[ch]`, `password.[ch]`, `sfu.[ch]` | CLI config; `select()` I/O loop with `SSL_pending()`; refcounted connections + per-conn `send_mutex`; bounded job queue; active session registry & push; SQLite transaction + 24h `operation_id` idempotency; UTF-8/JSON validation & routing; password-redacted file logging; PBKDF2-SHA256; Janus VideoRoom HTTP client. |
| **Server Handlers (`server/`)** | `h_auth.c`, `h_project.c`, `h_task.c`, `h_chat.c`, `h_comment.c`, `h_dm.c`, `h_file.c`, `h_call.c`, `handlers.h` | Single-responsibility request handlers for auth, projects/invitations (+ shared membership/push helpers), tasks, group chat, task comments, 1-to-1 DMs, separate-socket file transfer, and calls/WebRTC signaling. |
| **Modular Client (`client/`)** | `main.c`, `conn.[ch]`, `render.[ch]`, `cli.[ch]`, `gantt.[ch]`, `transfer.[ch]` | Argument parsing; TLS/plaintext transport + pending table + PING/reconnect/catch-up; RES/EVENT display & dedup; CLI parser; task cache + live-refreshing ASCII Gantt; background file-socket upload/download workers. |
| **Tools & Deploy** | `tools/rawclient.c`, `tools/call_bridge.py`, `tools/call_ui/*`, `docker-compose.yml` | Raw framing tester (`!split`, `!pair`, `!flood`, `!len`); stdlib HTTP/HTTPS + RFC 6455 WS/WSS ↔ TeamFlow TCP/TLS bridge; browser WebRTC mesh UI; optional Janus VideoRoom container. |
| **Database** | `schema.sql` | 10 SQLite tables with foreign keys, `CHECK` constraints, `UNIQUE` indexes (`users`, `projects`, `memberships`, `invitations`, `tasks`, `chat_messages`, `direct_messages`, `task_comments`, `files`, `call_sessions`, `operations`). |

---

## 3. Wire Protocol & Framing

Defined in [common/protocol.h](../common/protocol.h) and encoded/decoded in [common/frame.c](../common/frame.c):

- **Frame format:** `[4-byte big-endian uint32 length N][N bytes strict UTF-8 JSON]`.
- **Size bounds:** `1 <= N <= 64 KiB` (`TF_FRAME_NORMAL_MAX`) for normal requests; up to `256 KiB` (`TF_FRAME_HARD_MAX`) specifically permitted for `RTC_DESCRIPTION` SDP payloads (`server/dispatch.c`). `N = 0` or `N > 256 KiB` is rejected before reading the body (`PROTOCOL_ERROR` / `MESSAGE_TOO_LARGE` + close).
- **Envelopes:**
  - `REQ`: `{"kind":"REQ","id":<1..2^53-1>,"type":"<ACTION>","data":{...}}`
  - `RES`: `{"kind":"RES","id":<same>,"status":"OK","data":{...}}` or `{"status":"ERROR","error":{"code":"...","message":"..."}}`
  - `EVENT`: `{"kind":"EVENT","type":"<EVENT_NAME>","data":{...}}`
- **Message printing rule:** `common/frame.c` prints `[SEND fd=N len=M] <raw JSON>` immediately before transmitting and `[RECV fd=N len=M] <raw JSON>` immediately upon framing a complete payload, with zero truncation or rewriting. Meanwhile `server/log.c` redacts `"password":"***"` before writing to `server.log`.
- **Error & connection policy (`server/dispatch.c`):**
  - Framing errors, invalid UTF-8, invalid JSON, missing/invalid `kind` or `id`, or oversized frames → best-effort `EVENT PROTOCOL_ERROR` and close connection.
  - Application errors (`UNKNOWN_TYPE`, `INVALID_REQUEST`, `NOT_LOGGED_IN`, `PERMISSION_DENIED`, `NOT_FOUND`, `VERSION_CONFLICT`, `IDEMPOTENCY_CONFLICT`, `FILE_TOO_LARGE`, `INVALID_CHUNK`, `TRANSFER_EXPIRED`, `CALL_NOT_ACTIVE`, `INVALID_SIGNAL`, `SFU_UNAVAILABLE`, `BUSY`) → `RES ERROR` while keeping the connection open.

---

## 4. Concurrency, Database Consistency & Reliability

1. **I/O & Threading (`server/net.c`, `server/pool.c`, `server/conn.c`):**
   - One I/O thread runs `select()` over the listen socket, a non-blocking wakeup pipe (`net_wake()`), and non-busy client sockets.
   - At most **one job is in flight per connection** (`c->busy`) to preserve per-client ordering while allowing different connections to execute in parallel across the worker pool (default 8 workers, queue capacity 256).
   - **Fixed lock hierarchy** prevents deadlocks: `db_lock` → `call_mutex` / `file_mutex`; `sessions_lock` is never held during socket I/O (recipients are copied with `conn_ref()` and pushed after unlock).
   - Every connection write is serialized by `conn->send_mutex` so frame headers and bodies never interleave.
2. **Transactions & Commit-Before-Notify (`server/request.c`, `server/dispatch.c`):**
   - Every handler runs inside a single SQLite `BEGIN IMMEDIATE` transaction (`req_begin`/`req_end`), ensuring atomic state updates.
   - Only after `COMMIT` succeeds does `dispatch.c` send `RES OK` to the requester and push `EVENT`s to other authorized sessions.
   - For external SFU HTTP calls (`h_create_call`), `req_abort()` explicitly rolls back the pre-check transaction before network I/O so `db_lock` is never held across remote HTTP calls.
3. **Idempotency & Optimistic Concurrency:**
   - All mutating requests require a UUID v4 `operation_id`. `server/request.c` prunes rows older than 24 h (`TF_OPERATION_TTL_SEC`), stores `(operation_id, user_id, type, payload_hash, result_json)` inside the mutation transaction, replays cached results on identical retries, and returns `IDEMPOTENCY_CONFLICT` if reused with a different payload.
   - Task mutations (`SET_TASK_STATUS`, `UPDATE_TASK`) enforce `expected_version`, returning `VERSION_CONFLICT` on stale updates (`server/h_task.c`).
4. **Auto-Reconnect & Catch-Up (`client/conn.c`, `client/render.c`):**
   - `ping_thread` sends `PING` after idle interval (`-i`, default 30 s); `receive_thread` triggers exponential-backoff reconnect (200 ms → 5000 ms) on disconnect or liveness timeout (`-t`, default 90 s).
   - On reconnect, the client automatically re-authenticates (`LOGIN`), replays any queued/in-flight mutations with their original `operation_id`, and executes catch-up reads (`LIST_PROJECTS`, `LIST_INVITATIONS`, `GET_TASKS`, `GET_CHAT_HISTORY` & `GET_DM_HISTORY` with tracked `after_message_id` cursors).

---

## 5. Separate-Socket File Transfer

Implemented in [server/h_file.c](../server/h_file.c) and [client/transfer.c](../client/transfer.c):
- **Non-blocking main session:** `UPLOAD_FILE` / `DOWNLOAD_FILE` authorize membership on the main socket and mint a short-lived CSPRNG token (default TTL 60 s, configurable via `-T`). The client opens a **separate TCP/TLS file socket** on the same port and binds it via `BIND_TRANSFER` / `BIND_DOWNLOAD`.
- **Integrity & limits:** 32 KiB raw chunks (`TF_CHUNK_RAW_MAX`) strictly Base64-encoded (`common/util.c`), max file size 10 MiB (`TF_FILE_MAX_BYTES`), streaming SHA-256 computed on both client and server (`EVP_MD_CTX`), atomic rename from `.part` to final file on `FINISH_UPLOAD`.
- **Security:** Client-supplied `file_name` is stored only as DB metadata; on-disk paths are strictly server-generated (`<storage_dir>/file_<id>_<rand>.bin`), neutralizing `../` path traversal. Pending grants are immediately revoked on `LOGOUT` or main-socket disconnect (`file_revoke_session`, `file_on_conn_close`).

---

## 6. Security: Passwords, TLS 1.2+ & Access Control

- **Password storage (`server/password.c`):** PBKDF2-HMAC-SHA256 with 100,000 iterations and 16-byte CSPRNG salt (`pbkdf2_sha256$100000$<salt>$<hash>`), verified via constant-time comparison (`CRYPTO_memcmp`).
- **TLS 1.2+ (`common/tls.c`, `server/net.c`, `client/conn.c`, `client/transfer.c`):**
  - Enabled on server with `-C cert.pem -K key.pem`; on client with `--tls [--ca cert.pem | --insecure]`.
  - Accepted/connected TLS sockets switch to `O_NONBLOCK`; all `SSL_read`/`SSL_write`/`SSL_pending` calls on a socket are serialized under one mutex so I/O and worker threads never race on a shared `SSL *`.
  - Both server `select()` and client `poll()` check `tls_pending(ssl) > 0` before sleeping, preventing stalled frames when multiple protocol frames arrive inside one TLS record.
- **Access control (`tests/test_acl.sh`):** Verified across all 31 protected actions for unauthenticated guests (`NOT_LOGGED_IN`), non-member outsiders (`PERMISSION_DENIED` / `NOT_FOUND`, zero leaked rows, zero leaked `EVENT`s), and non-owner project members on owner-only actions (`INVITE_MEMBER`, `END_CALL`).

---

## 7. WebRTC Video Calls & Signaling

Implemented in [server/h_call.c](../server/h_call.c), [server/sfu.c](../server/sfu.c), [tools/call_bridge.py](../tools/call_bridge.py), and [tools/call_ui/](../tools/call_ui/):
- **Call control & signaling:** `CREATE_CALL` (single active call per project, idempotent via `operation_id`), `JOIN_CALL`, `LEAVE_CALL`, `END_CALL` (project owner only), `GET_ACTIVE_CALL`, `RTC_DESCRIPTION` (supports > 64 KiB SDP), and `ICE_CANDIDATE` (supports both candidate objects and `null` end-of-candidates). Disconnected/logged-out participants are automatically detached (`call_on_conn_leave`) with `PARTICIPANT_LEFT` pushed to peers.
- **Browser media client (`tools/call_bridge.py` + `tools/call_ui/`):** A pure Python 3 stdlib HTTP/HTTPS + RFC 6455 WS/WSS bridge proxies browser frames verbatim into TeamFlow's TCP/TLS protocol. The web UI runs glare-free WebRTC mesh negotiation (`target_pc_id` routing) with real webcam/mic (`getUserMedia`) or an animated **Synthetic Test Camera** for single-laptop demos, plus a real-time TeamFlow protocol log viewer.
- **Optional Janus SFU (`server/sfu.c`, `docker-compose.yml`):** Passing `-S http://127.0.0.1:8088/janus` creates/destroys real Janus VideoRoom rooms via HTTP and cleanly rolls back with `SFU_UNAVAILABLE` if the SFU is unreachable.

---

## 8. Verification & Test Matrix

Environment verified: **Linux (WSL2, GCC 15.2.0, SQLite 3.46.1, OpenSSL 3.5.5, Python 3)**.  
Build command: `make clean && make` → **0 warnings**.  
Memory/UB check: integrated codebase previously verified under `-fsanitize=address,undefined` with 0 sanitizer errors.

| # | Test Suite | Checks | Scope Verified |
| --- | --- | :---: | --- |
| 1 | `tests/test_schema.sh` | 13 | SQLite constraints: non-member assignee, dates, task status, duplicates, 10 MiB file cap, self-DM check |
| 2 | `tests/test_frame` | 15 | Incremental decode: split header/body, coalesced frames, 1-byte feed, 0 / 256 KiB+1 rejection, byte-identical `[RECV]` |
| 3 | `tests/test_net.sh` | 23 | `PING`, byte-identical console frames, error policies, 2000-frame flood isolation (< 0.5 s), `kill -9` cleanup, `BUSY` queue limit |
| 4 | `tests/test_m2.sh` | 54 | Auth + PBKDF2 + log redaction, projects/invites/events, tasks + `VERSION_CONFLICT`, `operation_id` replay/conflict, CLI workflow |
| 5 | `tests/test_m3_chat.sh` | 13 | 3-member group chat broadcast, `after_message_id`, dedup, outsider isolation, CLI `chat`/`history` |
| 6 | `tests/test_m3_comments.sh` | 11 | Task comments, `COMMENT_ADDED` push, missing task `NOT_FOUND`, ACL, CLI `comment`/`comments` |
| 7 | `tests/test_m3_dm.sh` | 13 | 2-way 1-to-1 DM, `after_message_id`, self-DM/unknown user, strict 3rd-party privacy isolation, CLI `dm`/`dmhistory` |
| 8 | `tests/test_m3_gantt.sh` | 4 | ASCII Gantt date range & `.`/`=`/`#` status rendering, live auto-refresh on `TASK_UPDATED`, `gantt off` |
| 9 | `tests/test_m3_file.sh` | 23 | 10 MiB & 0-byte SHA-256 round-trip, concurrent `GET_TASKS` (< 1 s) during upload, `../` path defense, bad chunk/Base64/size, `CANCEL_UPLOAD`, `LOGOUT` revocation, `-T 1` expiry |
| 10 | `tests/test_m4_calls.sh` | 20 | Call lifecycle, > 64 KiB SDP relay, ICE object/null relay, `INVALID_SIGNAL`, abrupt disconnect auto-leave, `CALL_NOT_ACTIVE`, mock Janus SFU create/destroy & `SFU_UNAVAILABLE` |
| 11 | `tests/test_m4_bridge.sh` | 13 | Bridge HTTP UI/`/health`, WS Ping/Pong, 2-peer > 64 KiB SDP & ICE routing, abrupt WS drop → `PARTICIPANT_LEFT`, HTTPS/WSS → TLS server |
| 12 | `tests/test_m4_tls.sh` | 6 | `openssl s_client`, auth/chat + 1 MiB file transfer over TLS, wire-capture proxy (0 plaintext), untrusted CA rejection, `--insecure`, 5-frame pipelined `SSL_pending()` |
| 13 | `tests/test_m4_reconnect.sh` | 5 | Server kill+restart auto-reconnect, automatic re-`LOGIN`, queued mutation retry dedup, `after_message_id` catch-up, silent-server PING timeout (`-i 1 -t 3`) |
| 14 | `tests/test_acl.sh` | 31 | Full ACL sweep: 31 protected guest actions, 25 outsider checks (0 leaks, 0 `EVENT`s), non-owner `INVITE_MEMBER` & `END_CALL` |
| **Total** | **`make test`** | **244** | **All 244 / 244 checks PASS** |

---

## 9. Implemented vs Planned & Known Limitations

| Area | Status | Notes |
| --- | --- | --- |
| Core networking, M0–M3, TLS, Reconnect, ACL, Calls & Signaling | **Implemented & verified** | Matches `Network prog.pdf` slides 15–43; also adds 1-to-1 private DM (`SEND_DM`/`GET_DM_HISTORY`) beyond original baseline. |
| WebRTC Media Client (D1) | **Implemented via browser bridge** | Replaced GStreamer `tf-call` C binary with stdlib `tools/call_bridge.py` + `tools/call_ui/` so Chrome/Edge handles webcam/mic/VP8/DTLS-SRTP reliably on Windows, macOS, and Linux without native GStreamer builds. Optional Janus SFU supported via `docker-compose.yml` + `-S`. |
| Cross-OS Verification (D4) | **Linux verified; macOS re-run pending** | M0–M2 were verified on macOS; M3–M4 were verified on Linux (GCC 15 / OpenSSL 3.5). Code uses POSIX APIs and `pkg-config`, and should be re-run with `make clean && make && make test` on macOS before the final presentation. |
| Campus Wi-Fi Client Isolation | **Operational workaround** | Campus Wi-Fi blocks direct laptop-to-laptop traffic; use a phone hotspot for 2-machine demos or the single-laptop multi-terminal + multi-tab fallback documented in [DEMO-SCRIPT.md](demo/DEMO-SCRIPT.md). |
