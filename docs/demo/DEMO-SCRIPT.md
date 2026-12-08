# TeamFlow progress demo: step-by-step route

Deck: [TeamFlow-progress-demo.pdf](TeamFlow-progress-demo.pdf) (21 pages).
Rehearsed on macOS with two real clients: every step below gave the result shown.

## Setup (before the room fills)

Open 3 terminals in the repo root and use a small font, because message lines are long.

```bash
make && rm -f teamflow.db server.log
```

Keep the deck open beside the terminals. Present slides 2 to 6 first, then switch to the terminals.

## Part 1: Protocol basics (M1), slides 7 to 11

**Step 1. Start the server** (terminal 1):

```bash
./server/server
```

Point at `listening on port 3000`.

**Step 2. PING with the real client** (terminal 2):

```bash
./client/client
```

Type `ping`. Show that the JSON after `[SEND]` on the client is the same as after `[RECV]` on the server, unchanged.
This is the lecturer's printing rule. Leave this client open.

**Step 3. TCP framing** (terminal 3):

```bash
printf '%s\n' '!split {"kind":"REQ","id":2,"type":"PING","data":{}}' '!pair {"kind":"REQ","id":3,"type":"PING","data":{}}' | ./tools/rawclient -t 300
```

Say: "Request 2 goes one byte at a time, and two copies of request 3 go in one send().
The server still cuts out exactly 3 frames."

**Step 4. Errors that keep the connection:**

```bash
printf '%s\n' '{"kind":"REQ","id":4,"type":"NOPE","data":{}}' '{"kind":"REQ","id":5,"type":"PING"}' '{"kind":"REQ","id":6,"type":"PING","data":{}}' | ./tools/rawclient -t 300
```

You get UNKNOWN_TYPE, then INVALID_REQUEST, then PING OK. The connection stays open.

**Step 5. Errors that close the connection:**

```bash
echo '{oops' | ./tools/rawclient -t 300
```

```bash
echo '!len 300000 x' | ./tools/rawclient -t 300
```

Each gets PROTOCOL_ERROR and the connection closes. Point out that the oversize length is rejected before the body is read.

**Step 6 (optional). BUSY:** stop the server (Ctrl+C) and restart it with 1 worker, a queue of 1 and 300 ms per job:

```bash
./server/server -w 1 -q 1 -d 300
```

Then, in terminal 3:

```bash
for i in 1 2 3; do echo "{\"kind\":\"REQ\",\"id\":$i,\"type\":\"PING\",\"data\":{}}" | ./tools/rawclient -t 1500 & done; wait
```

One request is handled, one waits in the queue, and one gets BUSY at once.
If time is short, show slide 11 instead.

Then restart the plain server with a fresh database for Part 2:

```bash
rm -f teamflow.db && ./server/server
```

## Part 2: Accounts, projects, tasks (M2), slides 12 to 15

Terminal 2 is **alice**, terminal 3 is **bob**. Start one client in each:

```bash
./client/client
```

Type each line and say the result in the last column.

| # | Where | Type | What the audience sees |
|---|---|---|---|
| 1 | alice | `projects` | ERROR NOT_LOGGED_IN |
| 2 | alice | `register alice alicepass1` | OK user_id 1 |
| 3 | alice | `register alice otherpass1` | ERROR USERNAME_TAKEN |
| 4 | alice | `login alice wrongpass1` | ERROR INVALID_CREDENTIALS |
| 5 | alice | `login alice alicepass1` | OK |
| 6 | bob | `register bob bobpass123`, then `login bob bobpass123` | OK user_id 2 |
| 7 | alice | `newproject TeamFlow demo` | OK project_id 1 |
| 8 | alice | `invite 1 2` | OK PENDING. **bob sees EVENT INVITATION_CREATED without typing anything** |
| 9 | bob | `invites`, then `accept 1` | ACCEPTED. **alice sees EVENT MEMBER_JOINED** |
| 10 | bob | `invite 1 1` | ERROR PERMISSION_DENIED (only the owner can invite) |
| 11 | alice | `newtask 1 2026-12-08 2026-12-20 2 Write protocol` | OK task 1, version 1. **bob sees EVENT TASK_CREATED** |
| 12 | bob | `status 1 IN_PROGRESS` | OK version 2. **alice sees EVENT TASK_UPDATED** |
| 13 | alice | `status 1 COMPLETED 1` | ERROR VERSION_CONFLICT (bob's change is not lost) |
| 14 | alice | `tasks 1` | The task shows dates, IN_PROGRESS and version 2 |

Then point at terminal 1. For each change the server prints the request, then the reply to the sender,
then the event to the other member. The order is: save, RES, then EVENT.

**Step 15. Log file:**

```bash
grep -o '"password":"[^"]*"' server.log | sort -u
```

It shows only `"password":"***"`. The console shows the raw message, as the lecturer asked; the log file hides passwords.

## Part 3: Wrap up, slides 16 to 21

- **Slide 16:** 103 automated checks pass (`make test`).
- **Slides 17 to 19:** video uses WebRTC. Call setup and signaling travel on our TCP protocol and are printed
  like every other message; the video goes to the SFU over UDP. Show the call flow and say the SFU and
  media library are still to be confirmed.
- **Slide 20:** next steps.

## If something goes wrong live

- **Backup:** slides 7 to 15 already hold real captures of these same scenarios, so present those instead.
- **"Address already in use" on restart:** wait a few seconds, or start with `./server/server -p 3001`
  and connect the clients with `./client/client 127.0.0.1 3001`.
- **Two laptops:** campus Wi-Fi blocks laptops from reaching each other ("No route to host").
  Put both laptops on a phone hotspot, get the server's IP with `ipconfig getifaddr en0`,
  and connect with `./client/client <that IP> 3000`. If that fails, run all terminals on one laptop.
- **Practice:** do one full run on the demo laptop beforehand. It has only been tested on macOS so far.
