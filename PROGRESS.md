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

- **Phase:** M0 and M1 done on branch `HA`, verified on macOS only. Both M1 halves (HA's server, ĐC's frame/rawclient/client) were written in one pass so ĐC can review and verify them; ĐC's own build is pending.
- **Code:** frame codec with `[SEND]`/`[RECV]` printing (`common/frame.c`); server with `select()` I/O thread, bounded pool, per-connection send mutex, log file and `PING` (`server/`); test tool `tools/rawclient`; terminal client with `ping`/`help`/`quit` and idle PING (`client/`). No accounts or database use yet.
- **Commands:** `make` builds `server/server`, `client/client`, `tools/rawclient`. `make test` runs the schema, frame and network tests. Needs `pkg-config`, OpenSSL (libcrypto) and SQLite 3 dev files.
- **Run by hand:** `./server/server` (options `-p port -w workers -q queue -l logfile -d delay_ms`; writes `server.log`), then `./client/client 127.0.0.1 3000` in another terminal and type `ping`.
- **Next step:** ĐC reviews M0 + M1 and runs `make && make test` on his laptop (D4); settle D1, D3, D5; start M2.

## Milestone status

| Milestone | Owner(s) | Status | Evidence |
| --- | --- | --- | --- |
| M0 Contract and skeleton | both | verified (macOS) | `make` builds with 0 warnings; `make test` 11/11 PASS (2026-12-08, Apple clang 21, SQLite 3.54.0, OpenSSL 4.1.0). Not yet built on ĐC's machine. |
| M1 Networking foundation | HA server, ĐC frame/client | verified (macOS), awaiting ĐC review | `make test` exit 0 on 2026-12-08: schema 11/11, frame 15/15, network 23/23; network tests passed twice in a row; clean rebuild with 0 warnings. |
| M2 Core workflow (+ D1 spike) | HA auth/projects, ĐC tasks/spike | todo | — |
| M3 Collaboration | ĐC chat/Gantt, HA files | todo | — |
| M4 Integration | HA calls/reconnect/TLS, ĐC media | todo | — |
| M5 Demo and report | both | todo | — |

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

## Decision log

| Date | Decision | By | Source |
| --- | --- | --- | --- |
| 2026-12-07 | Language C (C11, POSIX sockets, pthreads) | HA | User request |
| 2026-12-07 | Client is a terminal CLI | HA | User answer |
| 2026-12-07 | Storage is SQLite | HA | User answer |
| 2026-12-07 | Protocol follows `Network prog.pdf` (length-prefixed JSON, REQ/RES/EVENT, separate file socket) | — | Design slides 15–17 |
| 2026-12-08 | Client and server print every frame unaltered, before send and on receipt, from `common/frame.c`; console shows raw passwords, log file stays redacted | HA | Lecturer's progress-demo note; PLAN.md §4 rule 8 |
| 2026-12-08 | Progress demo targets end of M2; fallback M1 + REGISTER/LOGIN | HA | PLAN.md §6 Progress demo |

## Open questions

| ID | Question | Status |
| --- | --- | --- |
| D1 | Video: WebRTC SFU (design slide 9) vs from-scratch UDP (earlier AGENT.md decision; proposal slide 3) | open |
| D2 | TLS from start or added in M4 | open (plan assumes M4) |
| D3 | Deadline / demo date | open |
| D4 | Demo OS: macOS or Linux lab machines | open |
| D5 | Progress-demo date | open |

## Session log (newest first)

- 2026-12-08 — M1 on branch `HA`: frame codec + printing, server core (select, pool, BUSY, log, PING), rawclient, client core, `tests/test_frame.c`, `tests/test_net.sh`. `make test` all pass on macOS. Known M1 limits: on peer EOF the server drops frames still buffered; reconnect not implemented (M4); log redaction left for M2 (no credentials yet).
- 2026-12-08 — PLAN.md: added message-printing rule (both sides, raw, before send / on receipt), progress-demo target (end of M2) and fallback, D5 demo date.
- 2026-12-08 — M0 on branch `HA`: protocol.h, Makefile, cJSON, schema.sql, stubs, schema test. `make` clean, `make test` 11/11 PASS on macOS.
- 2026-12-08 — Added .gitignore (build outputs, SQLite DB, logs, uploaded-file storage, CLAUDE.md kept local).
- 2026-12-07 — Added CLAUDE.md so agents read PLAN.md/PROGRESS.md first and update PROGRESS.md with each change.
- 2026-12-07 — Agent read both PDFs and the class C exercises (`../../test/network prog`), wrote PLAN.md and this file. No code yet. Note: `Network prog.pdf` replaced an earlier `Network prog design.pdf` that described a cinema booking app; this plan uses only the new file. `AGENT.md` / `AGENTS.md` were already deleted in the working tree and were left as is.
