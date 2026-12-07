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

- **Phase:** Planning done; M0 not started.
- **Code:** none yet. No build or test commands exist.
- **Next step:** settle D1 (video) and D3 (deadline), then start M0.

## Milestone status

| Milestone | Owner(s) | Status | Evidence |
| --- | --- | --- | --- |
| M0 Contract and skeleton | both | todo | — |
| M1 Networking foundation | HA server, ĐC frame/client | todo | — |
| M2 Core workflow (+ D1 spike) | HA auth/projects, ĐC tasks/spike | todo | — |
| M3 Collaboration | ĐC chat/Gantt, HA files | todo | — |
| M4 Integration | HA calls/reconnect/TLS, ĐC media | todo | — |
| M5 Demo and report | both | todo | — |

## Task status

Add rows as tasks start; task names follow PLAN.md §6.

| Task | Owner | Status | Evidence / notes |
| --- | --- | --- | --- |
| `common/protocol.h` from design slides 15–32 | both | todo | |
| Makefile, layout, vendored cJSON | HA | todo | |
| `schema.sql` | HA | todo | |

## Decision log

| Date | Decision | By | Source |
| --- | --- | --- | --- |
| 2026-12-07 | Language C (C11, POSIX sockets, pthreads) | HA | User request |
| 2026-12-07 | Client is a terminal CLI | HA | User answer |
| 2026-12-07 | Storage is SQLite | HA | User answer |
| 2026-12-07 | Protocol follows `Network prog.pdf` (length-prefixed JSON, REQ/RES/EVENT, separate file socket) | — | Design slides 15–17 |

## Open questions

| ID | Question | Status |
| --- | --- | --- |
| D1 | Video: WebRTC SFU (design slide 9) vs from-scratch UDP (earlier AGENT.md decision; proposal slide 3) | open |
| D2 | TLS from start or added in M4 | open (plan assumes M4) |
| D3 | Deadline / demo date | open |
| D4 | Demo OS: macOS or Linux lab machines | open |

## Session log (newest first)

- 2026-12-08 — Added .gitignore (build outputs, SQLite DB, logs, uploaded-file storage, CLAUDE.md kept local).
- 2026-12-07 — Added CLAUDE.md so agents read PLAN.md/PROGRESS.md first and update PROGRESS.md with each change.
- 2026-12-07 — Agent read both PDFs and the class C exercises (`../../test/network prog`), wrote PLAN.md and this file. No code yet. Note: `Network prog.pdf` replaced an earlier `Network prog design.pdf` that described a cinema booking app; this plan uses only the new file. `AGENT.md` / `AGENTS.md` were already deleted in the working tree and were left as is.
