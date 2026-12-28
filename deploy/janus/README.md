# TeamFlow WebRTC Call Setup (Relay Mesh & Optional Janus SFU)

TeamFlow supports two video call setups using the **same** TCP/TLS wire protocol (`CREATE_CALL`, `JOIN_CALL`, `LEAVE_CALL`, `END_CALL`, `GET_ACTIVE_CALL`, `RTC_DESCRIPTION`, `ICE_CANDIDATE`):

## Mode 1 — Zero-dependency P2P / Mesh Relay (Recommended for Live Demo)

No Docker or external SFU required. `server/server` relays `RTC_DESCRIPTION` and `ICE_CANDIDATE` frames directly between call participants using `target_pc_id`, and browsers negotiate encrypted DTLS-SRTP media peer-to-peer.

```bash
# Terminal 1: TeamFlow server
./server/server

# Terminal 2: WebRTC browser bridge (pure Python 3 stdlib)
python3 tools/call_bridge.py --http-port 8080 --server-host 127.0.0.1 --server-port 3000
```

Open **http://127.0.0.1:8080** in two browser tabs (Chrome / Edge / Safari / Firefox):
- Tab 1: log in as `alice`, select project `#1`, click **Start Call**.
- Tab 2: log in as `bob`, select project `#1`, click **Join Active Call**.
- Tip: if testing on a single laptop without two webcams, choose **Synthetic Test Camera** in one or both tabs to see live animated WebRTC video frames arrive over `RTCPeerConnection`.

### Connecting over TLS + Two Laptops on a Hotspot/LAN

Browsers require HTTPS to grant `getUserMedia` webcam access on non-localhost IPs. Generate a throwaway demo certificate once:

```bash
openssl req -x509 -newkey rsa:2048 -nodes -keyout demo-key.pem -out demo-cert.pem \
  -days 1 -subj "/CN=127.0.0.1" -addext "subjectAltName=IP:127.0.0.1"

# TeamFlow server with TLS
./server/server -C demo-cert.pem -K demo-key.pem

# Bridge serving HTTPS/WSS to browsers and talking TLS to TeamFlow server
python3 tools/call_bridge.py --listen 0.0.0.0 --http-port 8443 \
  --cert demo-cert.pem --key demo-key.pem \
  --server-host 127.0.0.1 --server-port 3000 --tls --ca demo-cert.pem
```

## Mode 2 — Optional Janus VideoRoom SFU (Docker)

When demonstrating the server's Janus VideoRoom HTTP room-lifecycle adapter (`server/sfu.c`):

```bash
docker compose up -d
./server/server -S http://127.0.0.1:8088/janus
```

When `CREATE_CALL` runs, `server/sfu.c` creates a real VideoRoom on `http://127.0.0.1:8088/janus` and stores the numeric room ID in `call_sessions.sfu_room_id`; `END_CALL` destroys the room. If Janus is stopped (`docker compose stop`), `CREATE_CALL` cleanly rolls back and returns `SFU_UNAVAILABLE`.
