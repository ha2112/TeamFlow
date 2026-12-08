# TeamFlow — Implementation Plan (2 people, C)

Team: **Trịnh Hồng Anh (HA)** and **Phạm Đức Cường (ĐC)**.
Sources: `TeamFlow — Network Programming Proposal .pdf` (proposal, 6 slides) and `Network prog.pdf` (design review, 44 slides). Slide numbers below are the numbers printed in each slide's footer.
Progress is tracked in [PROGRESS.md](./PROGRESS.md). This file is the plan; change it only when scope or decisions change.

---

## 1. What we are building (from the PDFs)

| Area | Requirement | Source |
| --- | --- | --- |
| Accounts | Register, login, logout; password stored as hash | design 6, 21 |
| Projects | Create project, invite member, accept/decline, list projects/members | design 6, 22 |
| Tasks | Create, assign, update; status `NOT_STARTED / IN_PROGRESS / COMPLETED`; `version` checks | design 6, 23, 34 |
| Gantt | Built on the client from task dates + status | design 7, 12, 23 |
| Chat & comments | Project chat, task comments, chat history with `after_message_id` | design 24 |
| Files | Upload/download on a **separate file socket**, 32 KiB base64 chunks, ≤10 MiB, SHA-256 | design 17, 20, 26, 27 |
| Video calls | Call control + signaling over main TCP; media via WebRTC SFU (**see decision D1**) | design 9, 28, 29 |
| Framing | 4-byte big-endian length + UTF-8 JSON; normal ≤64 KiB, hard cap 256 KiB | design 15, 20 |
| Envelopes | `REQ` / `RES` / `EVENT`; server push to authorized sessions | design 16, 25 |
| Reliability | `operation_id` dedup (24 h), `expected_version`, PING every 30 s, reconnect + catch-up | design 19, 30 |
| Errors | Error codes + connection policy (keep vs close) | design 31, 32 |
| Concurrency | `select()` + bounded worker jobs; one writer per socket; queue limits | design 11; proposal 4 |
| Logging | Server logs every received and sent message, credentials redacted | design 7, 21; proposal 4 |
| Message printing | Client **and** server print every message: just before sending and as soon as it is received, unaltered (no cutting, merging or editing) | Lecturer's progress-demo note (2026-12-08) |
| Security | TLS on main and file sockets | design 10, 17, 33 |
| Demo | Two clients: shared task update, chat, file, video call | proposal 5 |

## 2. Agreed technical choices

| Choice | Decision | Why |
| --- | --- | --- |
| Language | C11, POSIX sockets, pthreads | User request; matches class code in `../../test/network prog` |
| Client | Terminal CLI (text mode) | User decision (2026-12-07) |
| Storage | SQLite via `sqlite3` C library | User decision; gives transactions + `UNIQUE` constraints the design relies on (design 12, 22) |
| JSON | Vendored **cJSON** (single `.c/.h`, MIT) | Smallest dependency that parses/builds JSON in C |
| Crypto | OpenSSL `libcrypto`: SHA-256, PBKDF2 password hash, random bytes (UUID/token), base64 | One library covers every crypto need in design 20, 21; `libssl` adds TLS later |
| Build | One `Makefile`; targets `server`, `client`, `test` | Same tools as class |

Reused patterns from class code (`multi-thread tcp/chat-server.c`, `chat-client.c`): `send_all()` loop, `SIGPIPE` ignored, `SO_REUSEADDR`, `SO_SNDTIMEO` for slow receivers, client receive thread printing while the user types, removing a socket from shared lists before `close()`.

## 3. Open decisions (must be settled before the milestone that needs them)

| ID | Question | Needed by | Recommendation |
| --- | --- | --- | --- |
| **D1** | Video media path. Design slide 9 chooses **WebRTC SFU**; the earlier (now deleted) AGENT.md recorded "video from scratch, not WebRTC" — proposal slide 3 says WebRTC does not demonstrate self-written UDP sockets. Which one is final? | M4 (spike in M2) | If WebRTC: **Janus VideoRoom** (SFU written in C) + a small C helper `tf-call` using **GStreamer `webrtcbin`** (camera capture, VP8, DTLS-SRTP, video window); our server relays SDP/ICE as `RTC_DESCRIPTION` / `ICE_CANDIDATE`. If from scratch: UDP with our own sequence numbers, jitter buffer and frame reassembly, server-relayed. Either way it is the highest-risk item, so run a spike early. |
| D2 | TLS from day one or added at the end? | M4 | Plaintext first behind a `conn_read/conn_write` wrapper, OpenSSL in M4. Note: with `select()`, check `SSL_pending()` before waiting again. |
| D3 | Deadline / demo date | Now | Plan below uses relative weeks; fill dates in PROGRESS.md. |
| D4 | Target OS for the demo (macOS vs Linux lab machines) | M1 | Build and run CI-style checks on both if possible; avoid macOS-only or Linux-only calls. |
| D5 | Progress-demo date | Now | Decides whether we show the M2 target or the fallback (§6, Progress demo). |

## 4. Architecture

```
            main TCP (REQ/RES/EVENT)            ┌──────────── server ─────────────┐
 client ───────────────────────────────────────▶│ I/O thread: accept + select()   │
  CLI      file TCP (BIND_*, FILE_CHUNK)        │  per-conn recv buffer → frames  │
  recv thread ─────────────────────────────────▶│  bounded job queue (BUSY if full)│
  tf-call (media, D1) ──▶ SFU / UDP relay       │ worker pool (N threads)         │
                                                │  parse → validate → auth → DB  │
                                                │  → RES → EVENT push            │
                                                │ SQLite (db mutex, transactions) │
                                                │ log file (recv/send, redacted)  │
                                                └─────────────────────────────────┘
```

Server rules (from design 11, 16, 30, 31 and proposal 4):
1. **I/O thread** owns `accept()` and `select()`. It reads bytes into each connection's buffer, cuts complete frames (read 4 bytes, validate N, wait for N bytes), and enqueues a job. Zero/oversized N → log, best-effort `PROTOCOL_ERROR` EVENT, close.
2. **One job in flight per connection** so a client's requests run in order; other connections run in parallel on the pool.
3. **Bounded queue + fixed pool** (e.g. 8 workers, 256 jobs). Queue full → `RES ERROR BUSY`.
4. **Writes**: every send goes through `conn_send_frame()` which holds that connection's send mutex for header + body. Workers never hold the sessions lock while sending: copy recipient list (with refcount) under lock, send after unlock.
5. **Commit before notify**: DB transaction commits, then RES to requester, then EVENT to other authorized sessions.
6. **Idempotency**: table `operations(operation_id, user_id, type, payload_hash, result_json, created_at)` written in the same transaction as the mutation; a repeat returns the cached result; same id + different payload → `IDEMPOTENCY_CONFLICT`.
7. **Disconnect**: remove from session/project maps, revoke transfer grants, drop refcount, close.
8. **Message printing (client and server)**: `common/frame.c` prints every frame on stdout, so both sides do it the same way:
   - **send**: right after encoding, before the first `send_all()`; **receive**: as soon as a complete frame is cut from the buffer, before JSON parsing.
   - Format: `[SEND fd=5 len=57] <JSON bytes exactly as on the wire>` / `[RECV fd=5 len=57] ...`. The 4-byte prefix is binary, so it is shown as `len=`; the JSON is never cut, re-formatted or redacted.
   - A frame rejected for its length (0 or > 256 KiB) is printed as `[RECV fd=5 len=N REJECTED]`, since its body is never read.
   - Console shows raw messages, passwords included (use throwaway demo passwords). The server **log file** keeps the redaction from design slide 21.

Code layout (created in M0):
```
common/   frame.[ch] protocol.h (types, error codes, limits) util.[ch] (uuid, base64, sha256, time) cJSON.[ch]
server/   main.c net.c pool.c conn.c session.c log.c db.c dispatch.c
          h_auth.c h_project.c h_task.c h_chat.c h_file.c h_call.c
client/   main.c conn.c recv.c cli.c render.c gantt.c transfer.c
tools/    rawclient.c   (send hand-written frames; used by tests and debugging)
tests/    test_frame.c test_*.sh
schema.sql  Makefile
```

## 5. Who owns what

Split by **vertical feature** (server handler + client command + tests for the same feature) so each person can demo their part end-to-end and you rarely edit the same file.

| Area | Owner | Reviewer |
| --- | --- | --- |
| `common/` frame codec, `protocol.h`, `tools/rawclient` | ĐC | HA |
| Server core: `net.c` select loop, `pool.c`, `conn.c`, `session.c`, `log.c`, `dispatch.c`, push | HA | ĐC |
| Client core: connect, receive thread, request-id table, EVENT printer, command loop | ĐC | HA |
| DB layer `db.c`, `schema.sql`, idempotency table | HA | ĐC |
| Accounts (REGISTER/LOGIN/LOGOUT, PBKDF2) | HA | ĐC |
| Projects + invitations | HA | ĐC |
| Tasks + versions + status state machine | ĐC | HA |
| Gantt (ASCII on client) | ĐC | HA |
| Chat, comments, history | ĐC | HA |
| File socket: upload/download, tokens, SHA-256 | HA | ĐC |
| Reconnect, PING/liveness, catch-up | HA | ĐC |
| Video: D1 spike, `tf-call`, call control, signaling | ĐC (lead) + HA (server call handlers) | both |
| TLS (D2) | HA | ĐC |
| Demo script + final report | both | — |

Shared files (`protocol.h`, `schema.sql`, `dispatch.c`'s action table): change only in a small separate commit and tell the other person.

Working agreement: one branch per task (`ha/…`, `dc/…`), PR reviewed by the other person, `make test` passes before merge, update PROGRESS.md in the same PR.

## 6. Milestones

Weeks are relative (fill real dates in PROGRESS.md once D3 is known). Each task lists its owner and how it is verified.

### M0 — Contract and skeleton (both, ~2 days)
| Task | Owner | Verify |
| --- | --- | --- |
| Transcribe types, limits, error codes, event names from design 15–32 into `common/protocol.h` | both (pair) | Each constant traces to a slide |
| Repo layout, `Makefile`, vendor cJSON, `.gitignore` for binaries/DB | HA | `make` builds empty `server` and `client` on both laptops |
| `schema.sql` from design 12–13 (+ `operations`, `version` on task) | HA | `sqlite3 tf.db < schema.sql` succeeds |

### M1 — Networking foundation (week 1–2) — proposal step 1
| Task | Owner | Verify |
| --- | --- | --- |
| `frame.c`: encode, incremental decode, length validation, SEND/RECV printing (server rule 8) | ĐC | `tests/test_frame`: split frames, two frames in one buffer, 1-byte-at-a-time, N=0, N>256 KiB; printed JSON is byte-identical to the frame body |
| `rawclient`: read JSON lines from stdin, send as frames, print frames received | ĐC | Talks to server PING |
| Server: listener, `select()` loop, per-conn buffers, bounded pool, BUSY, send mutex, logging, disconnect cleanup, `PING` → `{server_time}` | HA | Two rawclients at once; flood from one doesn't stall the other; kill a client → resources freed (log line); pool size 1 + queue 1 → BUSY seen |
| Client core: connect, receive thread, pending-request table, prints RES/EVENT, idle PING | ĐC | Client and server consoles each show `[SEND]` then the peer's `[RECV]` with the same bytes for PING; server log shows both directions |

### M2 — Core workflow (week 3–4) — proposal step 2
| Task | Owner | Verify |
| --- | --- | --- |
| `db.c` wrapper (one connection, mutex, `BEGIN IMMEDIATE`), idempotency helper | HA | Same `operation_id` twice → one row, same result |
| REGISTER / LOGIN / LOGOUT, PBKDF2, GUEST/AUTHENTICATED state (design 33) | HA | Wrong password → `INVALID_CREDENTIALS`; protected REQ as guest → `NOT_LOGGED_IN`; console shows the raw LOGIN frame, log file shows password redacted |
| CREATE_PROJECT, INVITE_MEMBER, LIST_INVITATIONS, RESPOND_INVITE, LIST_PROJECTS, GET_PROJECT(_MEMBERS); events INVITATION_CREATED, MEMBER_JOINED | HA | Script: A creates, invites B, B accepts → A sees MEMBER_JOINED; non-owner invite → `PERMISSION_DENIED`; second accept → `INVITATION_NOT_PENDING` |
| CREATE_TASK, UPDATE_TASK, SET_TASK_STATUS, GET_TASKS/GET_TASK; versions; TASK_CREATED/UPDATED push | ĐC | Stale `expected_version` → `VERSION_CONFLICT` and no change; non-member → `PERMISSION_DENIED`, no EVENT; assignee outside project rejected; start > due rejected |
| Client commands for all of the above | ĐC (tasks), HA (auth/projects) | Manual two-terminal run |
| **D1 video spike** (throwaway): two machines exchange live video with the chosen approach | ĐC | Recorded proof it works on our laptops before M4 starts |

### Progress demo — target: end of M2
Lecturer's rule: prove the designed protocol is implemented by printing every client/server message, unaltered, before sending and on receipt (server rule 8).

| Item | Detail |
| --- | --- |
| Target | End of M2: covers REQ/RES/EVENT, server push, error codes, `operation_id`, `expected_version` |
| Fallback (demo before M2 is done) | M1 + REGISTER/LOGIN/LOGOUT: shows framing and the GUEST/AUTHENTICATED states (slides 33, 36) |
| Setup | Three terminals from a clean DB: server, client A, client B; every console prints `[SEND]`/`[RECV]` |
| Script | Follow sequence diagrams slides 36–38 step by step: register + login both → A creates project, invites B → B accepts (A gets MEMBER_JOINED) → A creates task (B gets TASK_CREATED) → B sets status (A gets TASK_UPDATED) |
| Error cases | Guest request → `NOT_LOGGED_IN`; wrong password → `INVALID_CREDENTIALS`; non-owner invite → `PERMISSION_DENIED`; stale version → `VERSION_CONFLICT`; same `operation_id` twice → cached result |
| Verify | Dry run twice; for each step, the sender's `[SEND]` bytes match the receiver's `[RECV]` bytes |

### M3 — Collaboration (week 5–6) — proposal step 3
| Task | Owner | Verify |
| --- | --- | --- |
| SEND_CHAT, GET_CHAT_HISTORY (`after_message_id`), ADD_COMMENT, GET_COMMENTS; events | ĐC | History after reconnect returns only newer messages; duplicate `operation_id` → one message |
| ASCII Gantt from GET_TASKS (bars from dates, symbol per status) | ĐC | Matches tasks in DB; refreshes on TASK_UPDATED |
| File socket: UPLOAD_FILE → token (60 s) → BIND_TRANSFER → FILE_CHUNK → FINISH_UPLOAD; DOWNLOAD_FILE → BIND_DOWNLOAD → READ_FILE → chunks → DOWNLOAD_COMPLETE | HA | 10 MiB binary file round-trips with identical SHA-256 (`shasum -a 256`); expired token → `TRANSFER_EXPIRED`; wrong index → `INVALID_CHUNK`; >10 MiB → `FILE_TOO_LARGE`; client file name with `../` never becomes a server path |
| Concurrency check from proposal 4 | both | B chats while A uploads 10 MiB: chat RES arrives in < 1 s (log timestamps) |

### M4 — Integration (week 7–8) — proposal step 4
| Task | Owner | Verify |
| --- | --- | --- |
| CREATE_CALL, JOIN_CALL, LEAVE_CALL, END_CALL, GET_ACTIVE_CALL, call events | HA (server) | Non-member JOIN → `PERMISSION_DENIED`; ended call → `CALL_NOT_ACTIVE` |
| Media per D1 (`tf-call` + SFU, or UDP relay) and signaling (RTC_DESCRIPTION, ICE_CANDIDATE) | ĐC | Two clients see each other's video |
| Reconnect: PING 30 s / 90 s timeout, backoff, re-LOGIN, catch-up reads | HA | Kill server mid-session → client reconnects and resyncs; a retried mutation is not duplicated |
| TLS on main and file sockets (D2) | HA | `openssl s_client` connects; Wireshark/tcpdump shows no plaintext JSON |
| Access-control test sweep | both | Script tries every action across projects as a non-member → all denied, no data leaked |

### M5 — Demo and report (final week)
| Task | Owner | Verify |
| --- | --- | --- |
| Demo script (proposal 5): two clients — task update, chat, file, video | both | Dry run twice from a clean DB |
| Report: protocol, architecture, what's implemented vs planned, logs | both | Every claim links to code or a log excerpt |

## 7. Risks

| Risk | Mitigation |
| --- | --- |
| Video in a C terminal app is much harder than everything else | D1 decided now, spike in M2, M4 has slack; demo the rest even if media slips |
| TLS + `select()` subtleties | Wrapper from M1, TLS added last (D2) |
| Deadlocks between sessions lock, conn send lock, DB mutex | Fixed lock order: sessions → conn; never send while holding sessions or DB lock |
| Printing 32 KiB base64 file chunks unaltered floods the console | Demo files with tiny files; printing is never truncated |
| Both editing `protocol.h` / `dispatch.c` | Small separate commits, tell each other |
| macOS vs Linux differences (OpenSSL path, `SO_NOSIGPIPE`) | `Makefile` uses `pkg-config`; test on both (D4) |
