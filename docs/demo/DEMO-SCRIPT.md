# TeamFlow Final Demo: Step-by-Step Route (M1–M4)

Complete live demonstration script covering every milestone in [PLAN.md](../../PLAN.md) (M1 networking, M2 core workflow, M3 collaboration & file socket, M4 TLS, auto-reconnect, ACL & live WebRTC video calls).

---

## Pre-Demo Setup (before presenting)

1. Open **4 terminals** in the repo root (use a small font so raw `[SEND]`/`[RECV]` frames are easy to read):
   - **T1**: TeamFlow server (`./server/server`)
   - **T2**: Client A (**alice**)
   - **T3**: Client B (**bob**)
   - **T4**: Auxiliary terminal (`rawclient`, `openssl`, `call_bridge.py`, log inspection)
2. Clean build and remove old state:
   ```bash
   make clean && make && rm -rf teamflow.db server.log storage/
   ```
3. Optional: pre-create a 2 MiB sample file for the file transfer demo:
   ```bash
   dd if=/dev/urandom of=/tmp/demo_2mb.bin bs=1048576 count=2 2>/dev/null
   sha256sum /tmp/demo_2mb.bin
   ```

---

## Part 1 — Wire Framing, Concurrency & Error Policy (M1)

1. **Start the server (T1):**
   ```bash
   ./server/server
   ```
   Point out `[INFO] TeamFlow server listening on port 3000`.

2. **Exact unaltered message printing (T2):**
   ```bash
   ./client/client 127.0.0.1 3000
   ```
   Type `ping`. Show that the JSON after `[SEND]` on T2 is **byte-for-byte identical** to `[RECV]` on T1, and vice versa.

3. **TCP stream framing — split & coalesced frames (T4):**
   ```bash
   printf '%s\n' '!split {"kind":"REQ","id":2,"type":"PING","data":{}}' '!pair {"kind":"REQ","id":3,"type":"PING","data":{}}' | ./tools/rawclient -t 300
   ```
   Explain: request 2 arrives 1 byte at a time, while two copies of request 3 arrive in a single `send()`. The server extracts all 3 frames cleanly.

4. **Recoverable vs fatal protocol errors (T4):**
   ```bash
   # Kept open: UNKNOWN_TYPE -> INVALID_REQUEST -> PING OK
   printf '%s\n' '{"kind":"REQ","id":4,"type":"NOPE","data":{}}' '{"kind":"REQ","id":5,"type":"PING"}' '{"kind":"REQ","id":6,"type":"PING","data":{}}' | ./tools/rawclient -t 300

   # Closed immediately: malformed JSON & oversize length rejected before body read
   echo '{oops' | ./tools/rawclient -t 300
   echo '!len 300000 x' | ./tools/rawclient -t 300
   ```

5. *(Optional)* **Queue backpressure (`BUSY`):** restart T1 with `./server/server -w 1 -q 1 -d 300`, run 4 parallel `rawclient` PINGs in T4 (`2 OK`, `2 BUSY`), then restart T1 cleanly (`rm -rf teamflow.db server.log storage/ && ./server/server`).

---

## Part 2 — Auth, Projects, Invitations & Optimistic-Locked Tasks (M2)

Start **alice** (T2) and **bob** (T3) with `./client/client 127.0.0.1 3000`:

| # | Terminal | Command | Expected Output & Concept Shown |
|---|---|---|---|
| 1 | T2 (alice) | `projects` | `ERROR NOT_LOGGED_IN` (guest guard) |
| 2 | T2 (alice) | `register alice alicepass1` → `login alice alicepass1` | `OK user_id 1` (PBKDF2-SHA256 100k rounds) |
| 3 | T3 (bob) | `register bob bobpass123` → `login bob bobpass123` | `OK user_id 2` |
| 4 | T2 (alice) | `newproject TeamFlow Final` | `OK project_id 1` |
| 5 | T2 (alice) | `invite 1 2` | `OK PENDING`; **bob receives `EVENT INVITATION_CREATED`** |
| 6 | T3 (bob) | `invites` → `accept 1` | `OK ACCEPTED`; **alice receives `EVENT MEMBER_JOINED`** |
| 7 | T3 (bob) | `invite 1 1` | `ERROR PERMISSION_DENIED` (owner-only action) |
| 8 | T2 (alice) | `newtask 1 2026-12-01 2026-12-10 2 Build chat` | `OK task_id 1 version 1`; **bob receives `EVENT TASK_CREATED`** |
| 9 | T2 (alice) | `newtask 1 2026-12-05 2026-12-20 1 Build files` | `OK task_id 2 version 1` |
| 10 | T3 (bob) | `status 1 IN_PROGRESS` | `OK version 2`; **alice receives `EVENT TASK_UPDATED`** |
| 11 | T2 (alice) | `status 1 COMPLETED 1` | `ERROR VERSION_CONFLICT` (stale version rejected cleanly) |

**Log redaction check (T4):**
```bash
grep -o '"password":"[^"]*"' server.log | sort -u
```
Shows only `"password":"***"` — console displays raw frames for protocol grading while `server.log` redacts credentials.

---

## Part 3 — Group Chat, 1-to-1 DM, Comments, Live Gantt & File Socket (M3)

1. **Live ASCII Gantt + auto-refresh:**
   - T2 (alice): `gantt 1` → renders ASCII timeline bars (`[PROG]` `====`, `[TODO]` `....`).
   - T3 (bob): `status 1 COMPLETED` → **alice's terminal immediately re-renders the Gantt chart** with `[DONE]` `####`.
   - T2 (alice): `gantt off` (to keep console clean for next steps).

2. **Group chat, comments & private 1-to-1 DM:**
   - T2 (alice): `chat 1 Hello team!` → bob receives `EVENT CHAT_MESSAGE_CREATED`.
   - T2 (alice): `comment 1 Looks great` → bob receives `EVENT COMMENT_ADDED`.
   - T2 (alice): `dm 2 Private note for Bob` → bob receives `EVENT DM_RECEIVED` (invisible to any 3rd project member).
   - T3 (bob): `history 1 0` and `dmhistory 1 0` → loads history with client-side display dedup.

3. **Separate-socket file upload & download (non-blocking):**
   - T2 (alice): `upload 1 /tmp/demo_2mb.bin`
   - While uploading, T3 (bob) immediately types `chat 1 Chat works while file uploads!` → chat replies immediately because file transfer uses a separate TCP socket.
   - Show `UPLOAD COMPLETE file_id=1 size=2097152 sha256=...` on T2 and `EVENT FILE_ATTACHED` on T3.
   - T3 (bob): `download 1 /tmp/demo_2mb_down.bin` → show `DOWNLOAD COMPLETE` and verify in T4:
     ```bash
     cmp /tmp/demo_2mb.bin /tmp/demo_2mb_down.bin && echo "BYTE-IDENTICAL"
     ```

---

## Part 4 — Auto-Reconnect, TLS 1.2+ & Live WebRTC Video Call (M4)

### 4A. Auto-Reconnect & Catch-Up (without restarting clients)
1. In **T1**, press `Ctrl+C` to kill the server mid-session.
2. In **T2 (alice)**, type `chat 1 Sent while server was down` → client prints `(queued SEND_CHAT for retry on reconnect)`.
3. In **T1**, restart `./server/server` (same DB).
4. Within ~1–2 s, **T2** automatically prints `Reconnected`, re-runs `LOGIN`, retries the queued chat, and triggers `RECONNECT RESYNC` (`LIST_PROJECTS`, `GET_TASKS`, `GET_CHAT_HISTORY` with `after_message_id`).

### 4B. TLS 1.2+ Encryption on Main & File Sockets
1. Stop plaintext server and generate a throwaway demo certificate (T4):
   ```bash
   openssl req -x509 -newkey rsa:2048 -nodes -keyout /tmp/tf-key.pem -out /tmp/tf-cert.pem \
     -days 1 -subj "/CN=127.0.0.1" -addext "subjectAltName=IP:127.0.0.1"
   ```
2. Start TLS server (T1):
   ```bash
   ./server/server -C /tmp/tf-cert.pem -K /tmp/tf-key.pem
   ```
3. Verify handshake with OpenSSL (T4) and connect client over TLS (T2):
   ```bash
   printf '' | openssl s_client -connect 127.0.0.1:3000 -CAfile /tmp/tf-cert.pem | grep "Verify return code"
   ./client/client --tls --ca /tmp/tf-cert.pem 127.0.0.1 3000
   ```
   Log in as `alice`, send a chat or upload a file — both main and file sockets are TLS 1.2+ encrypted.

### 4C. Full Jira-Style React Web UI & Live WebRTC Video Call (Browser Bridge)
1. Build the React Web UI once (if `web/dist/` is not yet built) and start the bridge pointing at the running TeamFlow server (T4):
   ```bash
   make web
   # If server is running with TLS:
   python3 tools/call_bridge.py --http-port 8080 --server-host 127.0.0.1 --server-port 3000 --tls --ca /tmp/tf-cert.pem --log-file bridge.log

   # Or if server is running plaintext:
   # python3 tools/call_bridge.py --http-port 8080 --server-host 127.0.0.1 --server-port 3000 --log-file bridge.log
   ```
2. Open **http://127.0.0.1:8080** in **two Chrome/Edge windows** side by side:
   - **Window 1**: log in as `alice` / `alicepass1`, open project `#1`.
   - **Window 2**: log in as `bob` / `bobpass123`, open project `#1` (and open the **Wire Protocol Log** drawer at the bottom to watch unaltered M1/M2 `[SEND]`/`[RECV]` frames live).
3. Demonstrate the full workspace over the TeamFlow wire protocol:
   - **Sprints & 5-stage workflow:** change a task status inline (`NOT_STARTED` → `IN_PROGRESS` → `IN_REVIEW` → `PASSED` → `COMPLETED`) and click **Complete Sprint** → `COMPLETED` tasks archive in Sprint 1 while unfinished tasks automatically carry over to Sprint 2 (`SPRINT_COMPLETED` pushed live to Window 2).
   - **Task Drawer & Separate-Socket File Transfer:** open a task, attach a file (shows dedicated `FILE#` WebSocket + SHA-256 verification without blocking chat), and verify `GET_TASK.files[]` & `FILE_ATTACHED` on Window 2.
   - **Live WebRTC Video Call:** in the Calls view, pick **Real Webcam & Mic** (or **Synthetic Test Camera** on a single laptop), click **Start Call** (Window 1) and **Join Active Call** (Window 2). Point out live remote video, ICE turning `connected`, and real `CREATE_CALL` / `JOIN_CALL` / `RTC_DESCRIPTION` / `ICE_CANDIDATE` frames in both the browser protocol console and T1 server console. Closing Window 2 pushes `PARTICIPANT_LEFT`; clicking **End Call** notifies all members.
4. *(Optional SFU demo)* If Docker is running, run `docker compose up -d` and start `./server/server -S http://127.0.0.1:8088/janus` to demonstrate live Janus VideoRoom creation/destruction (`server/sfu.c`).

---

## Part 5 — Automated Test Suite Proof

Run the full automated suite (14 suites, 239 checks) in one command:
```bash
make test
```

---

## Troubleshooting & Fallback

- **Campus Wi-Fi blocks laptop-to-laptop traffic (`No route to host`):** connect both laptops to a **phone hotspot**, find the server IP (`ipconfig getifaddr en0` on macOS or `hostname -I` on Linux), and pass it to `./client/client <IP> 3000`.
- **Browser webcam permission on a 2nd laptop over LAN/hotspot:** Chrome/Edge require HTTPS for `getUserMedia` on non-localhost IPs — launch `call_bridge.py` with `--listen 0.0.0.0 --http-port 8443 --cert /tmp/tf-cert.pem --key /tmp/tf-key.pem` (see [deploy/janus/README.md](../../deploy/janus/README.md)), or run both tabs on `http://127.0.0.1:8080` on a single laptop.
- **`Address already in use`:** wait 2 seconds or pass `-p 3001` to the server and `3001` to clients.
- **No webcam available during demo:** select **Synthetic Test Camera** in the browser UI — streams live animated WebRTC video frames with timestamps across real `RTCPeerConnection`s.
