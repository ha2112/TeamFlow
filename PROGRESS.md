# TeamFlow — Progress Log

Plan: [PLAN.md](./PLAN.md). Team: Trịnh Hồng Anh (HA), Phạm Đức Cường (ĐC).

## How to update this file (humans and agents)

- Read this file and PLAN.md before starting work.
- Update it **in the same commit** as the work: change the task's status, add evidence, add one line to the session log.
- Status values: `todo` · `doing` · `done` (implemented) · `verified` (checks below passed). Only write `verified` with evidence: the command run and its result, or the manual steps and what was seen.
- Keep proposed, implemented and verified behavior separate. Record failures and limitations plainly.
- Record decisions in the decision log with the date and who decided. Don't rewrite old entries; add a new one that supersedes them.
- Keep it short: replace stale lines in the tables; the session log is the only append-only part (newest first).

## Current state

- **Phase:** M0–M5 complete and verified on Linux (GCC 15.2.0, SQLite 3.46.1, OpenSSL 3.5.5): all 14 automated test suites (244 checks) pass with 0 warnings, final demo route (`docs/demo/DEMO-SCRIPT.md`) and technical report (`docs/REPORT.md`) completed. Only remaining pre-demo check: re-run `make clean && make && make test` on HA's macOS laptop (D4) and rehearse the live demo once.
- **Code:** frame codec with `[SEND]`/`[RECV]` printing (`common/frame.c`), strict Base64/UUID/random helpers (`common/util.c`), OpenSSL TLS 1.2+ transport (`common/tls.c`). Server (`server/`): `select()` I/O thread with `SSL_pending()` support, bounded pool, per-connection send/SSL lock, log file (passwords redacted), SQLite with one transaction per request (`db.c`, `request.c`), sessions and EVENT push (`session.c`), PBKDF2 passwords (`password.c`), Janus VideoRoom HTTP adapter (`sfu.c`), and handlers for accounts (`h_auth.c`), projects/invitations (`h_project.c`), tasks (`h_task.c`), group chat (`h_chat.c`), comments (`h_comment.c`), 1-to-1 DMs (`h_dm.c`), separate-socket file transfer (`h_file.c`), and calls/signaling (`h_call.c`). Test tool `tools/rawclient`. WebRTC browser bridge (`tools/call_bridge.py` + `tools/call_ui/` + optional `docker-compose.yml` for Janus). Modular terminal client (`client/`): `main.c` (entrypoint), `conn.c` (TLS, pending table, PING, reconnect & catch-up), `render.c` (RES/EVENT display & dedup), `cli.c` (command parser), `gantt.c` (task cache + live ASCII Gantt), and `transfer.c` (background TLS/plaintext file-socket upload/download).
- **Commands:** `make` builds `server/server`, `client/client`, `tools/rawclient`. `make test` runs all 14 test suites (schema, frame, net, M2, M3 chat/comments/DM/Gantt/file, M4 calls/bridge/TLS/reconnect, ACL). Needs `pkg-config`, OpenSSL (`libssl` + `libcrypto`), SQLite 3 dev files, and Python 3.
- **Run by hand (from the repo root):** `./server/server` (options `-p port -w workers -q queue -l logfile -D database -s schema -f storage -T token_ttl_sec -S janus_url -C cert.pem -K key.pem -d delay_ms`), `./client/client [--tls --ca cert.pem] [-i idle_sec -t timeout_sec] 127.0.0.1 3000`, and for the full Jira-style React Web UI + WebRTC calls build once with `make web` then run `python3 tools/call_bridge.py` and open `http://127.0.0.1:8080`.
- **Next step:** Re-verify `make clean && make && make test` on macOS (D4) and do one dry run of `docs/demo/DEMO-SCRIPT.md` before final presentation.

## Milestone status

| Milestone | Owner(s) | Status | Evidence |
| --- | --- | --- | --- |
| M0 Contract and skeleton | both | verified (macOS + Linux) | `make` builds with 0 warnings; `make test` PASS on both macOS and Linux. |
| M1 Networking foundation | HA server, ĐC frame/client | verified (macOS + Linux) | `tests/test_frame` (15/15) + `tests/test_net.sh` (23/23) PASS with 0 warnings. |
| M2 Core workflow (+ D1 spike) | HA auth/projects, ĐC tasks/spike | verified (macOS + Linux) except D1 spike | `tests/test_m2.sh` (54/54) PASS with 0 warnings. D1 live media spike pending. |
| M3 Collaboration | ĐC chat/DM/comments/Gantt, HA files | verified (Linux) | PRs #1–#5 merged: `test_m3_chat.sh` (13/13), `test_m3_comments.sh` (11/11), `test_m3_dm.sh` (13/13), `test_m3_gantt.sh` (4/4), `test_m3_file.sh` (23/23) all PASS with 0 warnings. |
| M4 Integration | HA calls/reconnect/TLS, ĐC media | verified (Linux) | PRs #6–#11: `test_m4_calls.sh` (20/20), `test_m4_bridge.sh` (13/13), `test_m4_tls.sh` (6/6), `test_m4_reconnect.sh` (5/5), `test_acl.sh` (31/31) all PASS with 0 warnings. |
| M5 Demo and report | both | done (awaiting final rehearsal on macOS) | Final demo route updated in `docs/demo/DEMO-SCRIPT.md` (M1–M4 incl. TLS, reconnect, WebRTC video call); full technical report written in `docs/REPORT.md` tracing all claims to code and 244/244 passing tests. |

## Task status

Add rows as tasks start; task names follow PLAN.md §6.

| Task | Owner | Status | Evidence / notes |
| --- | --- | --- | --- |
| `common/protocol.h` from design slides 15–32 | HA (ĐC to review) | done | Each group cites its slide. Assumptions marked `ASSUMPTION`: port 3000, one port for main and file sockets, RTC event names reuse request names. |
| Makefile, layout, vendored cJSON | HA | verified | cJSON v1.7.18 (+ MIT license) from github.com/DaveGamble/cJSON; stubs print `cJSON 1.7.18, SQLite 3.54.0, OpenSSL 4.1.0` and `{"kind":"REQ","id":1,"type":"PING","data":{}}`. |
| `frame.c`: encode, decode, length checks, SEND/RECV printing | ĐC (written by HA's agent) | verified | `tests/test_frame`: split header/body, two frames in one buffer, byte-at-a-time, leftover bytes, N=0 and N=256 KiB+1 rejected, N=256 KiB accepted, printed line byte-identical, `REJECTED` marker. |
| `tools/rawclient` | ĐC (written by HA's agent) | verified | Used by `tests/test_net.sh`; directives `!split`, `!pair`, `!flood`, `!len`, `!sleep` for framing tests. |
| Server: `select()` loop, pool, BUSY, send mutex, log, cleanup, PING | HA | verified | `tests/test_net.sh`: PING → `server_time`; split/paired frames answered; UNKNOWN_TYPE / INVALID_REQUEST keep the connection; bad JSON, N=0, N>256 KiB, PING >64 KiB, invalid UTF-8, kind≠REQ, id 0 → PROTOCOL_ERROR/MESSAGE_TOO_LARGE event + close; B answered within 0.5 s while A floods 2000 PINGs (A gets all 2000); `kill -9` client → log `closed` + `freed`, active=0; `-w 1 -q 1 -d 300` with 4 clients → 2 BUSY, 2 OK. |
| Client core: receive thread, request table, idle PING | ĐC (written by HA's agent) | verified | Client `[SEND]` bytes == server `[RECV]` bytes and back (test_net); `ping` prints raw frames + `PING #1 OK`; manual run: idle PING sent by itself after 30 s with no command. 90 s no-reply exit not tested. |
| `schema.sql` | HA | verified | `make test`: non-member assignee, start > due, bad status, duplicate membership/username/operation_id, bad invite status and file > 10 MiB are each rejected by the intended constraint. Assumed values: member_role OWNER/MEMBER, call status ACTIVE/ENDED. |

| Accounts: REGISTER/LOGIN/LOGOUT, PBKDF2, guest/logged-in states | HA | verified | `tests/test_m2.sh`: guest request NOT_LOGGED_IN; duplicate USERNAME_TAKEN; short password and username with space INVALID_REQUEST; wrong password and unknown user INVALID_CREDENTIALS; hashes stored as `pbkdf2_sha256$100000$...`; console shows raw LOGIN, log file shows `"password":"***"` with the real `len=`. |
| Projects + invitations, INVITATION_CREATED / MEMBER_JOINED | HA | verified | `tests/test_m2.sh`: create, replay same operation_id (one row), IDEMPOTENCY_CONFLICT; invite pushes INVITATION_CREATED to bob; accept pushes MEMBER_JOINED to alice and saves membership; second answer INVITATION_NOT_PENDING; non-owner invite PERMISSION_DENIED; someone else's invitation NOT_FOUND. |
| Tasks + versions, TASK_CREATED / TASK_UPDATED | ĐC (written by HA's agent) | verified | `tests/test_m2.sh`: create v1 pushes TASK_CREATED; status v1 to v2 pushes TASK_UPDATED; stale version VERSION_CONFLICT with no change; bad status INVALID_STATUS; non-member assignee, start after due, 2026-02-30 rejected; patch v2 to v3; outsider gets PERMISSION_DENIED and no EVENTs; requester gets RES, not its own EVENT. |
| Client commands for M2 | ĐC (written by HA's agent) | verified | `tests/test_m2.sh` part 3 drives `client/client`: register, login, newproject with spaces, newtask with dates, status and edit using cached versions, UUID v4 operation_ids. |
| M3 Group Chat: SEND_CHAT, GET_CHAT_HISTORY, CHAT_MESSAGE_CREATED | ĐC | verified | `tests/test_m3_chat.sh` (13/13 PASS): 3-member group broadcast, `after_message_id` history filtering, `operation_id` replay & IDEMPOTENCY_CONFLICT, non-member PERMISSION_DENIED with 0 EVENTs, CLI `chat`/`history` + display dedup. |
| M3 Task Comments: ADD_COMMENT, GET_COMMENTS, COMMENT_ADDED | ĐC | verified | `tests/test_m3_comments.sh` (11/11 PASS): ADD_COMMENT + COMMENT_ADDED push, `operation_id` replay & IDEMPOTENCY_CONFLICT, missing task NOT_FOUND, non-member PERMISSION_DENIED with 0 EVENTs, CLI `comment`/`comments` + display dedup. |
| M3 1-to-1 Direct Messages: SEND_DM, GET_DM_HISTORY, DM_RECEIVED | ĐC | verified | `tests/test_m3_dm.sh` (13/13 PASS) + `tests/test_schema.sh` (13/13 PASS): 2-way realtime DM, `after_message_id` filtering, `operation_id` replay & IDEMPOTENCY_CONFLICT, self-DM / missing user checks, strict privacy isolation (3rd member in same project gets 0 DMs and empty history), CLI `dm`/`dmhistory` + display dedup. |
| M3 ASCII Gantt from GET_TASKS with live refresh | ĐC | verified | `client/gantt.[ch]`, `tests/test_m3_gantt.sh` (4/4 PASS): renders date bars with `.`/`=`/`#` status symbols + unscheduled tasks, and auto-refreshes on `TASK_UPDATED`. |
| Separate-socket file transfer (10 MiB, SHA-256, tokens) | ĐC | verified | `common/util.[ch]`, `server/h_file.c`, `client/transfer.[ch]`: `UPLOAD_FILE`/`BIND_TRANSFER`/`FILE_CHUNK`/`FINISH_UPLOAD`/`CANCEL_UPLOAD`/`GET_TRANSFER_STATUS`/`DOWNLOAD_FILE`/`BIND_DOWNLOAD`/`READ_FILE`; server-generated paths; LOGOUT grant revocation & token TTL (`-T`); `tests/test_m3_file.sh` 23/23 PASS (10 MiB & 0-byte SHA-256 round-trip, concurrent requests < 1 s during upload). |
| Modular client & shared server helpers refactor | ĐC | verified | Split monolithic `client/main.c` into `client/main.c`, `client/conn.[ch]`, `client/render.[ch]`, `client/cli.[ch]` alongside `gantt.[ch]` and `transfer.[ch]`; deduplicated shared helpers in `server/h_project.c`. |
| Calls, WebRTC signaling & Janus SFU HTTP adapter | ĐC | verified | `server/h_call.c`, `server/sfu.[ch]`, `client/cli.c`: `CREATE_CALL`/`JOIN_CALL`/`LEAVE_CALL`/`END_CALL`/`GET_ACTIVE_CALL`/`RTC_DESCRIPTION`/`ICE_CANDIDATE`; >64 KiB SDP support; auto-detach on disconnect/logout; optional `-S <janus_url>` HTTP VideoRoom adapter with `SFU_UNAVAILABLE` rollback; `tests/test_m4_calls.sh` 20/20 PASS. |
| TLS 1.2+ transport on main & file sockets (`common/tls`, `-C`/`-K`, `--tls`/`--ca`) | ĐC | verified | `common/tls.[ch]`, `server/conn.[ch]`, `server/net.[ch]`, `server/main.c`, `client/conn.[ch]`, `client/transfer.[ch]`, `client/main.c`: OpenSSL TLS 1.2+ with serialized non-blocking I/O and `SSL_pending()` handling; `tests/test_m4_tls.sh` 6/6 PASS (s_client, main + 1 MiB file socket over TLS, wire capture 0 plaintext, untrusted CA rejection, pipelined 5-frame record). |
| Client reconnect, retry dedup, chat/DM/task catch-up & PING timeout | ĐC | verified | `client/conn.[ch]`, `client/render.c`, `client/cli.c`, `client/main.c`: exponential backoff reconnect, automatic re-`LOGIN`, queued mutation retry retaining `operation_id`, catch-up (`LIST_PROJECTS`, `LIST_INVITATIONS`, `GET_TASKS`, `GET_CHAT_HISTORY`/`GET_DM_HISTORY` with `after_message_id`), configurable `-i`/`-t` PING timeout; `tests/test_m4_reconnect.sh` 5/5 PASS. |
| Access-control (ACL) full sweep | ĐC | verified | `tests/test_acl.sh` 31/31 PASS across all M2+M3+M4 actions: all 31 protected guest actions (`NOT_LOGGED_IN`), outsider project/task/chat/comment/DM/file/call checks (`PERMISSION_DENIED`/`NOT_FOUND`, 0 leaks, 0 `EVENT`s), and non-owner `INVITE_MEMBER` & `END_CALL` (`PERMISSION_DENIED`). |
| WebRTC browser bridge, UI & Janus SFU compose (D1) | ĐC | verified | `tools/call_bridge.py` (stdlib HTTP/HTTPS + RFC 6455 WS/WSS <-> TeamFlow TCP/TLS), `tools/call_ui/` (mesh `RTCPeerConnection` with real webcam or synthetic test camera + live protocol log), `docker-compose.yml` + `deploy/janus/README.md`; `tests/test_m4_bridge.sh` 13/13 PASS (including >64 KiB SDP routing and WSS->TLS). |
| Jira-inspired React Web UI, Sprints & M1/M2 wire log (`web/`) | ĐC | verified | White/ocean-blue React SPA (`web/`) with Jira Sprint backlog list (5 fixed statuses `NOT_STARTED`/`IN_PROGRESS`/`IN_REVIEW`/`PASSED`/`COMPLETED`, inline status selector, `COMPLETE_SPRINT` keeping Done archived and carrying unfinished forward, `SPRINT_COMPLETED` push), Task detail drawer (`GET_TASK.files[]` + comments + separate-socket 10 MiB file upload/download with SHA-256), visual Gantt timeline, left/right-aligned Group Chat & 1-to-1 DM, `INVITE_MEMBER` by `user_id` or `username`, WebRTC video calls, auto-reconnect, and M1/M2 live wire protocol log drawer; `make web` + `make test` 251/251 PASS (`test_m4_bridge.sh` 19/19, `test_acl.sh` 32/32). |
| Formal LaTeX Protocol Specification (`docs/spec/`) | ĐC | verified | Complete Overleaf-ready RFC-style English LaTeX specification (`main.tex` + 11 modular chapters + 5 TikZ vector diagrams): exhaustively documents all 39 `REQ` types, 20 `EVENT` types, 23 `ERROR` codes, 12 SQLite tables, 8 indexes, 251-check verification matrix, and 2-machine deployment topology; automated linter verifies 100% coverage & 0 syntax issues. |
| M5 final demo script & technical report | ĐC | done | `docs/demo/DEMO-SCRIPT.md` updated for full M1–M4 live demo (incl. TLS, reconnect, WebRTC browser bridge); `docs/REPORT.md` documents architecture, wire protocol, reliability, security, WebRTC, and 244-check verification matrix. |

## Decision log

| Date | Decision | By | Source |
| --- | --- | --- | --- |
| 2026-12-07 | Language C (C11, POSIX sockets, pthreads) | HA | User request |
| 2026-12-07 | Client is a terminal CLI | HA | User answer |
| 2026-12-07 | Storage is SQLite | HA | User answer |
| 2026-12-07 | Protocol follows `Network prog.pdf` (length-prefixed JSON, REQ/RES/EVENT, separate file socket) | — | Design slides 15–17 |
| 2026-12-08 | Client and server print every frame unaltered, before send and on receipt, from `common/frame.c`; console shows raw passwords, log file stays redacted | HA | Lecturer's progress-demo note; PLAN.md §4 rule 8 |
| 2026-12-08 | Progress demo targets end of M2; fallback M1 + REGISTER/LOGIN | HA | PLAN.md §6 Progress demo |
| 2026-12-08 | M2 server rules not fixed by the design (request rules are marked ASSUMPTION in code; locking and push rules are explained in comments): one SQLite connection and lock, one transaction per request (commit, then RES, then EVENTs); PBKDF2-SHA256 100000 rounds; REGISTER and LOGIN only while logged out; invites by user_id (design has no user lookup); members or users with a pending invite cannot be invited again; status changes only through SET_TASK_STATUS (UPDATE_TASK patch: title, description, assignee_id, start_date, due_date); EVENTs go to all sessions of affected users except the requesting connection; only successful mutations are stored for dedup | HA's agent | `server/dispatch.c`, `server/request.c`, `server/h_*.c` |
| 2026-12-08 | Video uses WebRTC with an SFU (from-scratch UDP dropped); app server carries call control and SDP/ICE signaling only | user (HA) | PLAN.md D1; design slides 9, 28, 29 |
| 2026-12-28 | Video media client uses a stdlib WebSocket-to-TCP/TLS browser bridge (`tools/call_bridge.py` + `tools/call_ui/`) running P2P/mesh signaling through `server/server` out of the box, with `docker-compose.yml` for optional Janus VideoRoom SFU (`-S`) | user (ĐC) | PLAN.md D1; `tools/call_bridge.py` |

## Open questions

| ID | Question | Status |
| --- | --- | --- |
| D1 | Video: WebRTC SFU (design slide 9) vs from-scratch UDP (earlier AGENT.md decision; proposal slide 3) | decided: WebRTC via `tools/call_bridge.py` + `tools/call_ui/` (P2P/mesh relay by default + optional Janus SFU via `docker-compose.yml` and `-S`) |
| D2 | TLS from start or added in M4 | open (plan assumes M4) |
| D3 | Deadline / demo date | open |
| D4 | Demo OS: macOS or Linux lab machines | open |
| D5 | Progress-demo date | open |

## Session log (newest first)

- 2026-12-28 — `dc/m5-protocol-spec-latex`: authored full Overleaf-ready RFC-style English LaTeX Protocol Specification (`docs/spec/main.tex` + 11 chapters + 5 TikZ diagrams) covering 100% of all 39 `REQ`, 20 `EVENT`, 23 `ERROR` codes, 12 SQLite tables, and 8 indexes; validated 100% coverage and 0 LaTeX lint issues.

- 2026-12-28 — `dc/m5-react-ui`: built full Jira-inspired React Web UI (`web/`, white & ocean-blue palette), added `sprints` table, 5-stage task statuses (`NOT_STARTED`/`IN_PROGRESS`/`IN_REVIEW`/`PASSED`/`COMPLETED`), `COMPLETE_SPRINT` + `SPRINT_COMPLETED` carry-over logic, `INVITE_MEMBER` by `user_id` or `username`, `GET_TASK.files[]`, aligned M3/M4 server `log_line` logs, and upgraded `tools/call_bridge.py` (`web/dist` + M1/M2 `--log-file`); verified `make clean && make && make test` 251/251 PASS with 0 warnings.

- 2026-12-28 — `dc/m5-demo-report`: updated `docs/demo/DEMO-SCRIPT.md` for full M1–M4 final demo, wrote comprehensive technical report `docs/REPORT.md` covering architecture, protocol, security, WebRTC, and 244-check verification matrix, and updated `PROGRESS.md`.

- 2026-12-28 — `dc/m4-webrtc-bridge`: added stdlib HTTP/HTTPS + RFC 6455 WS/WSS bridge (`tools/call_bridge.py`), WebRTC browser call client UI (`tools/call_ui/` with real webcam + synthetic test camera + live protocol inspector), optional Janus SFU `docker-compose.yml`, and `tests/test_m4_bridge.sh` (13/13 PASS).

- 2026-12-27 — `dc/m4-acl`: expanded access-control sweep `tests/test_acl.sh` across all M2+M3+M4 actions (guest, outsider, non-owner); 31/31 PASS. All 10 feature PRs (#1–#10) merged into `main`.
- 2026-12-27 — `dc/m4-reconnect`: implemented client auto-reconnect with exponential backoff, automatic re-LOGIN, queued mutation retry retaining `operation_id`, full state catch-up (tasks, chat & DM `after_message_id`), and `-i`/`-t` PING liveness timeout; `tests/test_m4_reconnect.sh` 5/5 PASS.
- 2026-12-27 — `dc/m4-tls`: implemented OpenSSL TLS 1.2+ transport (`common/tls.[ch]`) across both main and file sockets (`-C`/`-K` with `SSL_pending()` before `select()`, client `--tls`/`--ca`/`--insecure`); `tests/test_m4_tls.sh` 6/6 PASS.
- 2026-12-27 — `dc/m4-calls`: implemented call lifecycle, WebRTC SDP/ICE signaling (>64 KiB SDP support, auto-leave on disconnect/logout), optional Janus SFU HTTP adapter (`-S`), and CLI call commands; `tests/test_m4_calls.sh` 20/20 PASS.
- 2026-12-27 — `dc/m4-client-refactor`: refactored monolithic `client/main.c` into single-responsibility modules (`conn`, `render`, `cli`, `main`) integrating all M3 features and deduplicated shared project/task helpers in `server/h_project.c`.
- 2026-12-27 — `dc/m3-file-socket`: implemented separate-socket file upload/download with Base64 chunking, SHA-256 verification, server-generated storage paths, token expiry (`-T`), LOGOUT grant revocation, and background client transfer workers; `tests/test_m3_file.sh` verified.
- 2026-12-27 — M3 ASCII Gantt on branch `dc/m3-gantt`: task cache + ASCII Gantt renderer (`client/gantt.[ch]`), `gantt <project_id|off>` CLI command + live refresh on `TASK_UPDATED` (`client/main.c`), and `tests/test_m3_gantt.sh` (4 checks). `make test` PASS on Linux.
- 2026-12-27 — M3 1-to-1 DM on branch `dc/m3-dm`: `direct_messages` table (`schema.sql`), `SEND_DM` / `GET_DM_HISTORY` / `DM_RECEIVED` (`common/protocol.h`, `server/h_dm.c`), CLI `dm` / `dmhistory` + dedup (`client/main.c`), and `tests/test_m3_dm.sh` (13 checks) + `tests/test_schema.sh`. `make test` PASS on Linux.
- 2026-12-27 — M3 task comments on branch `dc/m3-comments`: `ADD_COMMENT` / `GET_COMMENTS` (`server/h_comment.c`), CLI `comment` / `comments` + display dedup (`client/main.c`), and `tests/test_m3_comments.sh` (11 checks). `make test` PASS on Linux.
- 2026-12-27 — M3 group chat on branch `dc/m3-group-chat`: `SEND_CHAT` / `GET_CHAT_HISTORY` (`server/h_chat.c`), CLI `chat` / `history` + display dedup (`client/main.c`), and `tests/test_m3_chat.sh` (13 checks including 3-member broadcast). `make test` PASS on Linux.
- 2026-12-08 — First two-machine run: on campus Wi-Fi ĐC got "No route to host" and no ping (client isolation; server listening on `*:3000`, local `nc` to the LAN IP succeeded). On a phone hotspot ĐC connected. Demo plan: phone hotspot, single-laptop fallback (DEMO-SCRIPT.md).
- 2026-12-08 — M2, deck and WebRTC decision committed (912b576) and pushed; `main` = `HA`. Live demo route written to `docs/demo/DEMO-SCRIPT.md`, rehearsed with two real clients on a scratch server (all 5 expected errors, pushes and log redaction seen).
- 2026-12-08 — D1 decided: video uses WebRTC with an SFU (PLAN.md D1, architecture, M4 and risk rows updated). Demo deck now 21 pages: M2 slides 12 to 15 filled from new `capture.sh` scenarios (auth, project, tasks), tests slide shows 103 checks, new WebRTC slides 17 to 19 (decision, call flow, plan). `build.py` gained `{{from:MARK:FILE}}`. Rebuilt and every changed page checked; slide text is ASCII except the two member names. Not done: SFU and media library choice, WebRTC test run.
- 2026-12-08 — `main` fast-forwarded to `HA` (4db489e, local). M2 written on `HA`: database layer, transactions and dedup, sessions and push, accounts, projects, invitations, tasks, client commands, `tests/test_m2.sh` (54 checks). Old scripts now use temporary databases. `make test` all pass on macOS. Not done: D1 spike, demo deck M2 slides, ĐC's review.
- 2026-12-08 — Progress-demo deck `docs/demo/TeamFlow-progress-demo.pdf` (17 pages, English): M1 slides use real console output from `docs/demo/capture.sh`; M2 slides 13–15 are marked placeholders. Rebuild: `sh docs/demo/capture.sh && python3 docs/demo/build.py` (needs Google Chrome and poppler).
- 2026-12-08 — M1 on branch `HA`: frame codec + printing, server core (select, pool, BUSY, log, PING), rawclient, client core, `tests/test_frame.c`, `tests/test_net.sh`. `make test` all pass on macOS. Known M1 limits: on peer EOF the server drops frames still buffered; reconnect not implemented (M4); log redaction left for M2 (no credentials yet).
- 2026-12-08 — PLAN.md: added message-printing rule (both sides, raw, before send / on receipt), progress-demo target (end of M2) and fallback, D5 demo date.
- 2026-12-08 — M0 on branch `HA`: protocol.h, Makefile, cJSON, schema.sql, stubs, schema test. `make` clean, `make test` 11/11 PASS on macOS.
- 2026-12-08 — Added .gitignore (build outputs, SQLite DB, logs, uploaded-file storage, CLAUDE.md kept local).
- 2026-12-07 — Added CLAUDE.md so agents read PLAN.md/PROGRESS.md first and update PROGRESS.md with each change.
- 2026-12-07 — Agent read both PDFs and the class C exercises (`../../test/network prog`), wrote PLAN.md and this file. No code yet. Note: `Network prog.pdf` replaced an earlier `Network prog design.pdf` that described a cinema booking app; this plan uses only the new file. `AGENT.md` / `AGENTS.md` were already deleted in the working tree and were left as is.
