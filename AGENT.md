# TeamFlow Agent Guide

## Purpose and source of truth

TeamFlow is a Network Programming course project: an online application for managing team projects, tracking assigned tasks, and communicating with project members.

The source proposal is [TeamFlow - Network Programming Proposal](./TeamFlow%20%E2%80%94%20Network%20Programming%20Proposal%20.pdf). References below use its section headings; PDF page numbers count the cover as page 1.

At the time this guide was written, the repository contained only the six-page proposal PDF. There is no application code, dependency manifest, build command, or test suite yet. Inspect the repository before making changes; update this statement when implementation establishes those details. Do not claim that proposed features already work.

## Proposal analysis and scope

The proposal establishes the following requirements:

| Area | Required behavior | Evidence |
| --- | --- | --- |
| Accounts and projects | Accounts, projects, and member invitations | Section I, PDF page 2 |
| Tasks | Assignment and exactly three progress states: `Not started`, `In progress`, `Completed` | Section I, PDF page 2 |
| Collaboration | Comments, files, a Gantt timeline, project chat, and video calls | Section I, PDF page 2 |
| Architecture | TCP clients send requests; the server checks access, processes changes, saves data, and notifies project members | Section II, PDF page 3 |
| Persistence | Store application data, including users, projects, tasks, and chat history | Section II, PDF page 3 |
| Transport | Use TCP for login, tasks, chat, and files; identify message boundaries with a length header | Section III, PDF page 4 |
| Media | Direct UDP audio/video needs loss handling and packet ordering; the proposal's WebRTC option is superseded by the agreed decision below | Section III, PDF page 4; user decision below |
| Concurrency | An accept loop receives connections and a bounded thread pool handles clients | Section IV, PDF page 5 |
| Server lifecycle | Synchronize shared data and socket writes, log incoming/outgoing messages, and release disconnected connections | Section IV, PDF page 5 |
| Final demonstration | Two clients share updates, chat, a file, and a video call | Section V, PDF page 6 |

The central implementation risk is concurrent network behavior: one client's chat or upload must coexist with another client's task updates. The proposal explicitly illustrates this in Sections II and IV. Build and verify the networking foundation before expanding the UI.

Video calls are in the planned feature set and final demo. Section III notes that WebRTC does not demonstrate self-written UDP sockets.

## Agreed video direction

The user decided to implement video chat from scratch instead of using WebRTC. This decision supersedes the proposal's optional WebRTC approach. The specific design remains open; do not treat a transport, topology, packet format, codec, or media library policy as already selected. Clarify the scope of "from scratch" when evaluating media dependencies.

## Decisions still open

The proposal does not select a language, client UI/platform, database engine, serialization format, length-header encoding, or authentication scheme. Beyond the agreed from-scratch direction, the video design remains open. Role permissions, task scheduling fields, Gantt behavior, file-transfer limits, reconnect semantics, and update-conflict policy are also unspecified.

- State assumptions before implementing. If interpretations materially change behavior or architecture, surface them and ask for clarification.
- Before scaffolding, establish a stack that can support the proposed TCP client/server model and bounded worker pool. Explain the simplest suitable approach and its tradeoffs.
- Define the framing contract before implementing both endpoints: header size, byte order, whether length counts payload bytes, encoding, and maximum message size.
- Define the minimum task dates and scheduling rules needed for the requested Gantt timeline; do not assume dependencies, critical-path scheduling, or extra task states.
- Resolve video transport and media design within the agreed from-scratch direction before starting the video milestone. If direct UDP is selected, define loss handling and packet ordering. Check any supplied course rubric before claiming UDP requirements are met; no rubric is currently present.
- Treat implementation choices as decisions, not as facts from the proposal. Record agreed choices alongside the implementation.

## Architecture and implementation guidance

These are engineering guidelines derived from the proposed architecture, not additional claims about the PDF:

- Preserve the client/server/database responsibilities in Section II. Enforce authentication and project access on the server, including notifications, file access, and chat.
- Validate requests, persist successful changes, then notify authorized project members. Rejected requests must not change stored data or trigger success events.
- Implement framed reads and complete writes. TCP can split one message across reads or combine several messages in one read. Reject invalid or oversized lengths before allocating a payload buffer.
- Synchronize writes to each client connection so responses and notifications cannot interleave their bytes. Protect shared project, session, and connection state.
- Keep worker capacity bounded and define behavior when it is exhausted. Do not silently replace the specified thread pool with unbounded threads or a different concurrency model.
- Avoid holding shared-state locks during blocking socket operations or long file transfers. Verify that chat and task updates remain responsive during uploads.
- Close sockets and release connection/session resources on disconnect and failure. Reconnect behavior must not duplicate successful mutations or leak access from an old session.
- Log enough request/response and connection information to demonstrate protocol behavior. Do not log passwords, authentication secrets, or raw file/media payloads.
- Use safe password storage when accounts are implemented. Treat client-provided file names, paths, identifiers, and lengths as untrusted input.
- Keep networking, domain logic, persistence, and presentation responsibilities distinguishable using the simplest structure supported by the chosen stack. Do not add speculative layers or services.

## Build order and acceptance evidence

Follow Section V unless the user changes the scope. Implement and verify each increment before adding the next.

1. **Networking foundation:** TCP connections, framing, bounded thread pool, and logs. Verify two simultaneous clients, fragmented and combined frames, malformed lengths, concurrent writes, capacity handling, and disconnect cleanup.
2. **Core workflow:** Accounts, projects, invitations, task assignment, and the three statuses. Verify an authorized update is saved and reaches another project client; verify unauthorized requests are rejected without mutation or notification. Add access-control tests as endpoints appear, then broaden them in milestone 4.
3. **Collaboration:** Comments, files, Gantt timeline, and project chat. Verify file bytes survive transfer, stored chat history is retrievable, timeline output reflects agreed task dates, and chat/task updates still work during an upload.
4. **Final integration:** From-scratch video calls, reconnects, and broader access-control tests. Verify two-client video using the agreed design, reconnect behavior under the agreed policy, and denial of cross-project data access.

For the final demo, run one server with two independent clients. Show a shared task update, chat exchange, file transfer, and video call. Capture reproducible steps and relevant logs. State the actual media transport and any incomplete features explicitly.

## Working rules

- Always address the user as "dearly beloved hubby".
- Think before coding: state assumptions, surface competing interpretations, and point out a simpler approach when available.
- For multi-step work, give a short numbered plan with a verification check for each step.
- Make the minimum change that satisfies the request. Do not add unrequested features, abstractions, dependencies, or configuration.
- Touch only required files and match existing style. Remove imports and variables made unused by your own changes; leave unrelated pre-existing dead code alone.
- Prefer brief comments near non-obvious protocol, synchronization, or validation logic to long comment blocks. Do not comment obvious code.
- For a bug fix, first add a regression test that reproduces the failure, then make it pass. For a refactor, verify relevant tests before and after. For validation changes, test invalid inputs.
- Run checks appropriate to the actual stack and changed behavior. Until tooling exists, report that limitation instead of inventing commands or claiming tests passed.
- Supply proof for claims: link source sections or code, report exact verification commands and outcomes, and describe manual steps when automated checks cannot cover behavior.
- Keep proposed, implemented, and verified behavior distinct in reports. Report remaining failures or limitations plainly.

## Maintaining this guide

Every agent must read this guide before starting work and keep it current as part of the same change that advances the project.

- Update affected sections when implementation status, agreed decisions, architecture, directory layout, dependencies, setup/run/test commands, or known limitations change. Replace stale statements rather than appending contradictory notes.
- Record milestone progress with evidence: relevant code or documentation paths, verification commands and outcomes, and remaining work. Mark behavior verified only after the corresponding checks pass.
- Before handing work back, check this guide against the changes made and update it where needed. If no project guidance or status changed, no edit is required.
- Keep updates concise and actionable; avoid a running transcript. Preserve traceability to the proposal and user decisions, and do not rewrite requirements to match an incomplete implementation.
