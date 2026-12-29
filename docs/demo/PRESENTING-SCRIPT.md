# TeamFlow: presenting script

For the 10 slides in [TeamFlow-final-presentation.pdf](TeamFlow-final-presentation.pdf), then a live demo on two devices.

- **HA** = Trịnh Hồng Anh, on laptop A. **ĐC** = Phạm Đức Cường, on device B.
- Quoted lines are what you say. Lines marked 👉 are what you do.
- Times assume calm speech, about 120 words a minute.

| Part | Speaker | Time |
| --- | --- | --- |
| Slides 1–2 | HA | 1:05 |
| Slides 3–4 | ĐC | 1:45 |
| Slides 5–8 | HA | 4:05 |
| Slides 9–10 | ĐC | 2:10 |
| Demo | both | about 4:00 |
| **Total** | | **about 13 minutes** |

**If you are short of time:** skip the paragraphs marked *(optional)*.

---

## Slides

### Slide 1. TeamFlow (HA)

> Good morning. We are Hồng Anh and Đức Cường, and this is TeamFlow, a task manager for small teams.
>
> Today we will not show every feature. We will show the network underneath: how we send messages over TCP, how one server handles many clients, and what happens when something goes wrong.

### Slide 2. Three kinds of traffic use three separate paths (HA)

👉 Point at line 1, then line 2, then the red line.

> We have three kinds of traffic, and each one has its own path.
>
> The main TCP socket carries login, tasks and chat. Files use a second TCP socket, so a big upload cannot block a chat message. Video goes over UDP, directly between the browsers.

👉 Point at the bridge.

> A browser cannot open a raw TCP socket. So this small bridge copies our messages between WebSocket and TCP, without changing them.
>
> Everything on TCP uses one message format. Đức Cường will explain it.

### Slide 3. A length header turns the byte stream into messages (ĐC)

> TCP gives us bytes, not messages. One send can arrive in many pieces, and two sends can arrive together.
>
> So every message starts with four bytes that say how long it is.

👉 Point at `2D`.

> Here, 2D in hex is 45. So the next 45 bytes are one JSON message.
>
> The server reads the length first and checks it. If the length is too big, it closes the connection, so nobody can make us reserve a huge buffer. If the message is not complete, it waits for more bytes.

👉 Point at the first two rows of the table.

> We tested the two hard cases. One message sent byte by byte is read as one message. Two messages in one send are read as two.

### Slide 4. The server answers one client and pushes to the others (ĐC)

👉 Follow the arrows from top to bottom.

> There are three kinds of message: a request, a response and an event.
>
> Alice changes a task. The server saves it first, then answers Alice, and then pushes an event to Bob. Bob did not ask for it. The order matters: if we pushed before saving and the save failed, Bob would see something that never happened.
>
> Now Bob sends a change based on an old copy. The server refuses it with VERSION_CONFLICT, so Alice's work is not lost.
>
> Next, Hồng Anh will show how the server does this for many clients at once.

### Slide 5. One thread watches every socket, eight threads do the work (HA)

👉 Follow the boxes from left to right.

> One thread watches all the sockets with select. It accepts clients, reads bytes and cuts them into messages. It never touches the database, so it stays fast.
>
> Complete messages go into a queue. Eight worker threads take them, do the work and send the replies.

👉 Point at the three cards.

> Threads bring danger, so we have three rules. One: each client has only one request running at a time, so replies stay in order. Two: each socket has a send lock, so two workers cannot mix their bytes. Three: we close a socket only when no thread is using it.
>
> *(optional)* The third rule matters because the system reuses socket numbers. If we closed too early, a worker could write to the wrong client.

### Slide 6. A full server says so at once instead of hanging (HA)

> What happens when there is too much work? For this test we made the server very small: one worker, one place in the queue, and 300 milliseconds per request.

👉 Point at each bar.

> Client 1 is answered after about 300 milliseconds. Client 2 waits, and is answered after about 600. Client 3 does not fit, so it gets BUSY after about 50 milliseconds, and it can try again.
>
> The table shows our other limits. My favourite is the second row. If a client sends too fast, we simply stop reading its socket. Its data fills the buffers, and TCP itself slows the client down.
>
> *(optional)* The third row is the opposite: a client that never reads. After two seconds our send gives up and we close it, so it cannot block a worker forever.

### Slide 7. Files use their own socket, so chat stays fast (HA)

> TCP delivers bytes in order. If a file used the main socket, a chat message would wait behind it. So files get their own connection.

👉 Follow steps 1 to 5.

> The client asks to upload and gets a token. It opens a second socket and shows the token. It sends the file in pieces of 32 kilobytes. At the end, the client and the server compare a SHA-256 hash, so we know that the file is correct.

👉 Point at 5.4 ms.

> Then we measured another user during a 10 megabyte upload. The slowest reply took 5.4 milliseconds. This was on one laptop, so a real network adds its own delay. But the upload does not block other people.

### Slide 8. After a crash, the client reconnects and catches up (HA)

> TCP does not always tell us when the other side is gone. So a quiet client sends a PING every 30 seconds. If nothing comes back for 90 seconds, the connection is dead.
>
> Then the client reconnects by itself. It waits 200 milliseconds, then 400, then 800, up to 5 seconds, so it does not flood a server that is just starting. It logs in again, sends again what got no answer, and asks only for the messages it missed.

👉 Point at the red card. Say this slowly.

> There is one risk, and we want to be honest about it. If the server saved a chat message but only the reply was lost, the client sends it again, and it is saved twice. A task change is safe, because its version number is old.
>
> Now Đức Cường will talk about security and video.

### Slide 9. TLS protects the TCP sockets, and video goes over UDP (ĐC)

👉 Point at the left diagram.

> TLS encrypts our TCP sockets. But it gave us a new problem: OpenSSL has its own buffer. The kernel buffer can be empty while decrypted data is still waiting inside OpenSSL. Then select sleeps, and a message that already arrived is stuck.
>
> So we read more than one full TLS record each time, and we call SSL_pending before every select.

👉 Point at the right diagram.

> For video, the setup goes through our server over TCP, so the server can check who may join. The picture and sound go directly between the browsers over UDP. In a live call, a late video frame is useless, so we do not want to wait for TCP to send it again.
>
👉 Point at the Janus box.

> This direct way is called a mesh. It is simple, but it does not grow well: in a call of four people, each browser uploads its video three times.
>
> The answer is an SFU, a server that only forwards video. Each browser uploads once, and the SFU sends it to the others. Our server can already open and close a room on an SFU called Janus. Sending the video through that room is our next step.

### Slide 10. All 241 checks pass, and we know the limits (ĐC)

> Our tests start the real server and connect real clients. All 241 checks pass.
>
> We also know what we would improve. For more than 128 clients, we would replace select with epoll. We would move the TLS handshake to a worker thread, because a slow client can delay the others. And for bigger video calls, we would send the video through the SFU.
>
> Now let us show it working on two devices.

---

## Live demo

### Before you go on stage

Set up both devices with the two-device steps (hotspot, certificate, server, bridge). Then:

1. Create `alice` on A and `bob` on B. Alice creates **one project** and invites Bob, and Bob accepts. On a fresh database this project has the number `1`.
2. Create one task called `Demo report`.
3. Open **Group Chat** on both browsers.
4. On A, have three terminals ready: the server (T1), the bridge (T2) and an empty one (T3). Make the T1 text large.
5. Make a file for the upload:

```bash
dd if=/dev/urandom of=/tmp/demo.bin bs=1048576 count=9
```

6. Try one video call and allow the camera on both devices. Then end the call.

### Demo 1. One message, one byte at a time (HA, 40 s)

👉 In T3, run:

```bash
echo '!split {"kind":"REQ","id":2,"type":"PING","data":{}}' | ./tools/rawclient
```

> This tool sends one message, but one byte at a time. Look at the server window: it printed one complete message, 45 bytes long. This is the length header from slide 3.

### Demo 2. Push, and chat during an upload (both, 60 s)

👉 HA: change the status of `Demo report`. ĐC: have **Sprints** open on B.

> **HA:** I change the status on my laptop. Đức Cường did not refresh, and the new status is already there. That is a pushed event.

👉 ĐC: go back to **Group Chat** and type a message, but do not send it yet. HA: open the task, click **Attach file** and choose `/tmp/demo.bin`. ĐC: press Enter while it uploads.

> **ĐC:** While the file uploads, I send a chat message. It does not wait, because the file is on another socket.

If the upload finishes first, say: "The upload was faster than my typing", and continue.

### Demo 3. Kill the server (HA, 60 s)

👉 In T3, start the terminal client and log in:

```bash
./client/client 127.0.0.1 3000
```

```
login alice <password>
```

👉 In T1, press **Ctrl+C**.

> I just stopped the server. Both clients see it, and they are trying to reconnect.

👉 In T3, type:

```
chat 1 sent while the server was down
```

> The client keeps this message and will send it later. Now I start the server again.

👉 In T1, start the same server command again. Wait up to 5 seconds.

> **ĐC:** My browser reconnected by itself, I am still signed in, and here is the message that was sent while the server was down.

### Demo 4. Video call (both, 60 s)

👉 HA: open **Video Call** and click **Start Call**. **Wait until HA sees their own picture.** Then ĐC clicks **Join Call**.

> **HA:** The call setup goes through our server over TCP. The picture you see now goes directly between the two devices over UDP.

👉 Point at the label **ICE: connected**.

### Closing (ĐC)

> So, that was TeamFlow: messages on top of a byte stream, one server for many clients, and clients that recover by themselves. Thank you. We are happy to take your questions.

### If something breaks

| Problem | Do this | Say this |
| --- | --- | --- |
| B cannot connect | Open a second Chrome window (Incognito) on A as Bob | "The network here blocks our devices, so we will use two clients on one laptop." |
| The camera does not work | Leave the call, tick **Synthetic test camera**, try again | "This is a generated picture, but it uses the same connection." |
| Nothing works | Go back to slides 3, 7 and 8 | "Here is the output from our own test run." |

---

## Likely questions

**Why TCP and not UDP for chat and tasks?**
> We need every message, in the right order. TCP already does that. For video, being on time matters more, so it uses UDP.

**Why a length header and not a newline at the end of each message?**
> With a length, we know exactly how many bytes to wait for, and we can refuse a message that is too big before we read it.

**Why select and not epoll?**
> Our limit is 128 connections, and select works on both macOS and Linux. For thousands of clients we would use epoll.

**Why not one thread per client?**
> Most clients are quiet most of the time, so most threads would only wait. With eight workers, the number of threads stays the same when more clients connect.

**Can a message be saved twice?**
> Yes, in one case: the server saved it, but the reply was lost. The usual fix is a unique ID for each request that the server remembers. We had this, and removed it to keep the protocol simple.

**How do you stop two people from overwriting each other?**
> Each task has a version number. A change must name the version it is based on. If that version is old, the server refuses it.

**How do you store passwords?**
> We never store the password itself. We store a salted PBKDF2-SHA256 hash with 100,000 rounds.

**Does the video go through your server?**
> No. Only the setup messages do. The picture and sound go directly between the browsers.

**Does your SFU work?**
> Partly. With the `-S` option, our server opens a Janus room when a call starts and closes it when the call ends. We tested this with a small test server in place of Janus. The browser client does not connect to the room yet, so the video still goes directly between the browsers.

**The report shows video going through the SFU. Is that right?**
> That is the design, not what runs today. Only the room control is finished.

**Why does an SFU forward video and not mix it?**
> Mixing means decoding every video and encoding it again, which needs a lot of CPU. An SFU only forwards packets.

**Why does the browser show a certificate warning?**
> We made the certificate ourselves for this demo. The connection is still encrypted, but the browser cannot check who made the certificate.

**The report says 239 checks. Why 241 here?**
> We found a bug in the browser bridge after we wrote the report. We fixed it and added two checks.
