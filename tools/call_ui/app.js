(() => {
  "use strict";

  const $ = (id) => document.getElementById(id);

  // ---- State ----------------------------------------------------------------
  let ws = null;
  let nextReqId = 1;
  const pending = new Map(); // reqId -> { type, resolve, reject }

  let me = null; // { user_id, username }
  let projects = [];
  let selectedProjectId = 0;
  let activeCall = null; // server GET_ACTIVE_CALL object

  // Current call participation state
  let callState = null; // { callId, projectId, myPcId, sfuRoomId, iceServers }
  let localStream = null;
  let syntheticStop = null;
  let micMuted = false;
  let camOff = false;

  // peerPcId -> { pc, username, negId, iceQueue, tileEl, videoEl, badgeEl }
  const peers = new Map();
  const peerNames = new Map(); // pcId -> username

  // ---- Helpers --------------------------------------------------------------
  function uuidV4() {
    if (window.crypto && crypto.randomUUID) return crypto.randomUUID();
    const b = new Uint8Array(16);
    crypto.getRandomValues(b);
    b[6] = (b[6] & 0x0f) | 0x40;
    b[8] = (b[8] & 0x3f) | 0x80;
    const hex = [...b].map((x) => x.toString(16).padStart(2, "0")).join("");
    return `${hex.slice(0, 8)}-${hex.slice(8, 12)}-${hex.slice(12, 16)}-${hex.slice(16, 20)}-${hex.slice(20)}`;
  }

  function logProto(dir, rawObjOrStr) {
    const el = $("protoLog");
    const ts = new Date().toISOString().slice(11, 23);
    let text = typeof rawObjOrStr === "string" ? rawObjOrStr : JSON.stringify(rawObjOrStr);
    // Keep console readable when large SDP frames arrive while preserving byte count.
    if (text.length > 360 && text.includes('"sdp"')) {
      text = `${text.slice(0, 260)} ... [total ${text.length} bytes]`;
    }
    el.textContent += `[${ts} ${dir}] ${text}\n`;
    if (el.textContent.length > 40000) {
      el.textContent = el.textContent.slice(-30000);
    }
    el.scrollTop = el.scrollHeight;
  }

  function setWsUi(state, label) {
    const dot = $("wsDot");
    dot.className = "dot" + (state === "ok" ? " ok" : state === "err" ? " err" : "");
    $("wsStatus").textContent = label;
  }

  function updateButtons() {
    const loggedIn = !!me;
    const inCall = !!callState;
    const hasProj = selectedProjectId > 0;
    const hasActive = !!activeCall;

    $("btnLogin").disabled = loggedIn || !ws || ws.readyState !== WebSocket.OPEN;
    $("btnRegister").disabled = loggedIn || !ws || ws.readyState !== WebSocket.OPEN;
    $("btnLogout").classList.toggle("hidden", !loggedIn);
    $("username").disabled = loggedIn;
    $("password").disabled = loggedIn;

    $("projectSelect").disabled = !loggedIn || inCall;
    $("btnRefreshProjects").disabled = !loggedIn || inCall;

    $("btnStartCall").disabled = !loggedIn || !hasProj || inCall || hasActive;
    $("btnJoinCall").disabled = !loggedIn || !hasProj || inCall || !hasActive;
    $("btnLeaveCall").disabled = !inCall;
    $("btnEndCall").disabled = !inCall;
    $("btnMute").disabled = !inCall;
    $("btnCam").disabled = !inCall;

    $("userBadge").textContent = loggedIn ? `${me.username} (#${me.user_id})` : "Guest";
    const badge = $("callBadge");
    if (inCall) {
      const mode = /^\d+$/.test(callState.sfuRoomId || "") ? `Janus SFU #${callState.sfuRoomId}` : "Relay Mesh";
      badge.textContent = `Call #${callState.callId} | ${callState.myPcId} | ${mode}`;
      badge.classList.remove("hidden");
    } else {
      badge.classList.add("hidden");
    }
  }

  // ---- TeamFlow WebSocket RPC -----------------------------------------------
  function connectWs() {
    const proto = location.protocol === "https:" ? "wss" : "ws";
    const url = `${proto}://${location.host}/ws`;
    setWsUi("wait", "Connecting...");
    ws = new WebSocket(url);

    ws.onopen = () => {
      setWsUi("ok", "Bridge connected");
      updateButtons();
    };

    ws.onclose = () => {
      setWsUi("err", "Disconnected");
      cleanupCallLocally();
      me = null;
      projects = [];
      selectedProjectId = 0;
      activeCall = null;
      for (const [, p] of pending) p.reject(new Error("WebSocket closed"));
      pending.clear();
      updateButtons();
      setTimeout(connectWs, 1500);
    };

    ws.onmessage = (ev) => {
      logProto("RECV", ev.data);
      let msg;
      try {
        msg = JSON.parse(ev.data);
      } catch {
        return;
      }
      if (msg.kind === "RES") {
        const entry = pending.get(msg.id);
        if (entry) {
          pending.delete(msg.id);
          if (msg.status === "OK") entry.resolve(msg.data || {});
          else entry.reject(new Error(`${msg.error?.code || "ERROR"}: ${msg.error?.message || ""}`));
        }
      } else if (msg.kind === "EVENT") {
        handleEvent(msg.type, msg.data || {});
      }
    };
  }

  function rpc(type, data = {}) {
    if (!ws || ws.readyState !== WebSocket.OPEN) {
      return Promise.reject(new Error("Not connected to bridge"));
    }
    const id = nextReqId++;
    const frame = { kind: "REQ", id, type, data };
    const text = JSON.stringify(frame);
    logProto("SEND", text);
    return new Promise((resolve, reject) => {
      pending.set(id, { type, resolve, reject });
      ws.send(text);
    });
  }

  // Keepalive PING every 25 s so server/proxy connections stay warm.
  setInterval(() => {
    if (ws && ws.readyState === WebSocket.OPEN) {
      rpc("PING", {}).catch(() => {});
    }
  }, 25000);

  // ---- Media capture (real webcam OR synthetic test stream) -----------------
  function createSyntheticStream(label) {
    const canvas = document.createElement("canvas");
    canvas.width = 640;
    canvas.height = 360;
    const ctx = canvas.getContext("2d");
    let frame = 0;
    const hue = Math.floor(Math.random() * 360);

    const draw = () => {
      frame++;
      ctx.fillStyle = `hsl(${(hue + Math.floor(frame / 4)) % 360}, 45%, 18%)`;
      ctx.fillRect(0, 0, canvas.width, canvas.height);

      // Moving wave bar proves live WebRTC video frames are arriving
      const x = (frame * 6) % (canvas.width + 120) - 60;
      ctx.fillStyle = `hsl(${(hue + 140) % 360}, 75%, 55%)`;
      ctx.fillRect(x, 0, 24, canvas.height);

      ctx.fillStyle = "#f8fafc";
      ctx.font = "bold 34px monospace";
      ctx.fillText(`TeamFlow: ${label}`, 32, 130);
      ctx.font = "24px monospace";
      ctx.fillText(new Date().toISOString().slice(11, 23) + `  frame #${frame}`, 32, 190);
      ctx.font = "18px sans-serif";
      ctx.fillStyle = "#cbd5e1";
      ctx.fillText("Synthetic WebRTC Video Stream", 32, 245);
    };
    draw();
    const timer = setInterval(draw, 50);
    const stream = canvas.captureStream(20);

    let audioCtx = null;
    try {
      const AC = window.AudioContext || window.webkitAudioContext;
      if (AC) {
        audioCtx = new AC();
        const dest = audioCtx.createMediaStreamDestination();
        const osc = audioCtx.createOscillator();
        const gain = audioCtx.createGain();
        gain.gain.value = 0.0001; // near-silent audio track for WebRTC audio m-line
        osc.connect(gain);
        gain.connect(dest);
        osc.start();
        dest.stream.getAudioTracks().forEach((t) => stream.addTrack(t));
      }
    } catch {
      // Video-only is fine if audio context is blocked
    }

    syntheticStop = () => {
      clearInterval(timer);
      if (audioCtx) audioCtx.close().catch(() => {});
    };
    return stream;
  }

  async function acquireLocalMedia() {
    stopLocalMedia();
    const mode = $("mediaSource").value;
    const label = me ? `${me.username} (#${me.user_id})` : "Local";

    if (mode === "webcam" && navigator.mediaDevices && navigator.mediaDevices.getUserMedia) {
      try {
        localStream = await navigator.mediaDevices.getUserMedia({ video: true, audio: true });
        $("localMode").textContent = "WEBCAM";
      } catch (err) {
        logProto("INFO", `Webcam unavailable (${err.message}); falling back to synthetic test stream`);
        localStream = createSyntheticStream(label);
        $("localMode").textContent = "SYNTHETIC";
      }
    } else {
      localStream = createSyntheticStream(label);
      $("localMode").textContent = "SYNTHETIC";
    }

    $("localVideo").srcObject = localStream;
    $("localLabel").textContent = `${label} (You)`;
    micMuted = false;
    camOff = false;
    $("btnMute").textContent = "Mute Mic";
    $("btnCam").textContent = "Camera Off";
  }

  function stopLocalMedia() {
    if (syntheticStop) {
      syntheticStop();
      syntheticStop = null;
    }
    if (localStream) {
      localStream.getTracks().forEach((t) => t.stop());
      localStream = null;
    }
    $("localVideo").srcObject = null;
    $("localLabel").textContent = "Local preview (not in call)";
    $("localMode").textContent = "IDLE";
  }

  // ---- WebRTC Peer Connection Management ------------------------------------
  function getOrCreatePeer(remotePcId, remoteName, negId) {
    if (peers.has(remotePcId)) {
      const existing = peers.get(remotePcId);
      if (remoteName) {
        existing.username = remoteName;
        existing.labelTextEl.textContent = `${remoteName} (${remotePcId})`;
      }
      if (negId) existing.negId = negId;
      return existing;
    }

    const pc = new RTCPeerConnection({
      iceServers: callState?.iceServers || [{ urls: "stun:stun.l.google.com:19302" }],
    });

    if (localStream) {
      localStream.getTracks().forEach((track) => pc.addTrack(track, localStream));
    }

    const tile = document.createElement("div");
    tile.className = "video-tile";
    tile.id = `tile-${remotePcId}`;

    const video = document.createElement("video");
    video.autoplay = true;
    video.playsInline = true;

    const labelBar = document.createElement("div");
    labelBar.className = "tile-label";
    const labelText = document.createElement("span");
    const displayName = remoteName || peerNames.get(remotePcId) || "Participant";
    labelText.textContent = `${displayName} (${remotePcId})`;
    const badge = document.createElement("span");
    badge.className = "ice-badge";
    badge.textContent = "new";

    labelBar.appendChild(labelText);
    labelBar.appendChild(badge);
    tile.appendChild(video);
    tile.appendChild(labelBar);
    $("videoGrid").appendChild(tile);

    const entry = {
      pc,
      remotePcId,
      username: displayName,
      negId: negId || `neg-${Date.now()}-${Math.floor(Math.random() * 1000)}`,
      iceQueue: [],
      tileEl: tile,
      videoEl: video,
      labelTextEl: labelText,
      badgeEl: badge,
    };
    peers.set(remotePcId, entry);

    pc.ontrack = (ev) => {
      if (ev.streams && ev.streams[0]) {
        video.srcObject = ev.streams[0];
      } else {
        if (!video.srcObject) video.srcObject = new MediaStream();
        video.srcObject.addTrack(ev.track);
      }
    };

    pc.oniceconnectionstatechange = () => {
      const st = pc.iceConnectionState;
      badge.textContent = st;
      badge.className =
        "ice-badge" +
        (st === "connected" || st === "completed" ? " connected" : st === "failed" ? " failed" : "");
    };

    pc.onicecandidate = (ev) => {
      if (!callState) return;
      const cand = ev.candidate
        ? {
            candidate: ev.candidate.candidate,
            sdpMid: ev.candidate.sdpMid,
            sdpMLineIndex: ev.candidate.sdpMLineIndex,
          }
        : null;
      rpc("ICE_CANDIDATE", {
        call_id: callState.callId,
        pc_id: callState.myPcId,
        target_pc_id: remotePcId,
        negotiation_id: entry.negId,
        candidate: cand,
      }).catch((e) => logProto("WARN", `ICE_CANDIDATE failed: ${e.message}`));
    };

    return entry;
  }

  async function flushIceQueue(entry) {
    while (entry.iceQueue.length > 0) {
      const cand = entry.iceQueue.shift();
      try {
        await entry.pc.addIceCandidate(cand);
      } catch (e) {
        logProto("WARN", `addIceCandidate: ${e.message}`);
      }
    }
  }

  async function startOfferTo(remotePcId, remoteName) {
    const entry = getOrCreatePeer(remotePcId, remoteName, null);
    const offer = await entry.pc.createOffer();
    await entry.pc.setLocalDescription(offer);
    await rpc("RTC_DESCRIPTION", {
      call_id: callState.callId,
      pc_id: callState.myPcId,
      target_pc_id: remotePcId,
      negotiation_id: entry.negId,
      description: { type: offer.type, sdp: offer.sdp },
    });
  }

  function removePeer(remotePcId) {
    const entry = peers.get(remotePcId);
    if (!entry) return;
    try {
      entry.pc.close();
    } catch {}
    entry.tileEl.remove();
    peers.delete(remotePcId);
  }

  function cleanupCallLocally() {
    for (const pcId of [...peers.keys()]) removePeer(pcId);
    peerNames.clear();
    stopLocalMedia();
    callState = null;
    updateButtons();
  }

  // ---- Incoming Server EVENTs -----------------------------------------------
  async function handleEvent(type, data) {
    if (type === "CALL_STARTED") {
      if (data.project_id === selectedProjectId) {
        await refreshActiveCall();
      }
    } else if (type === "CALL_ENDED") {
      if (callState && data.call_id === callState.callId) {
        logProto("INFO", `Call #${data.call_id} ended by owner`);
        cleanupCallLocally();
      }
      if (data.project_id === selectedProjectId) {
        await refreshActiveCall();
      }
    } else if (type === "PARTICIPANT_JOINED") {
      if (data.pc_id && data.username) peerNames.set(data.pc_id, data.username);
      if (data.project_id === selectedProjectId && !callState) {
        await refreshActiveCall();
      }
    } else if (type === "PARTICIPANT_LEFT") {
      if (data.pc_id) removePeer(data.pc_id);
      if (data.project_id === selectedProjectId && !callState) {
        await refreshActiveCall();
      }
    } else if (type === "RTC_DESCRIPTION") {
      if (!callState || data.call_id !== callState.callId) return;
      const remotePcId = data.pc_id;
      const desc = data.description;
      if (!remotePcId || !desc) return;
      const entry = getOrCreatePeer(remotePcId, peerNames.get(remotePcId), data.negotiation_id);
      try {
        await entry.pc.setRemoteDescription(new RTCSessionDescription(desc));
        await flushIceQueue(entry);
        if (desc.type === "offer") {
          const answer = await entry.pc.createAnswer();
          await entry.pc.setLocalDescription(answer);
          await rpc("RTC_DESCRIPTION", {
            call_id: callState.callId,
            pc_id: callState.myPcId,
            target_pc_id: remotePcId,
            negotiation_id: data.negotiation_id || entry.negId,
            description: { type: answer.type, sdp: answer.sdp },
          });
        }
      } catch (e) {
        logProto("ERROR", `RTC_DESCRIPTION handling failed: ${e.message}`);
      }
    } else if (type === "ICE_CANDIDATE") {
      if (!callState || data.call_id !== callState.callId) return;
      const remotePcId = data.pc_id;
      if (!remotePcId) return;
      const entry = getOrCreatePeer(remotePcId, peerNames.get(remotePcId), data.negotiation_id);
      const cand = data.candidate ? new RTCIceCandidate(data.candidate) : null;
      if (entry.pc.remoteDescription && entry.pc.remoteDescription.type) {
        try {
          await entry.pc.addIceCandidate(cand);
        } catch (e) {
          logProto("WARN", `addIceCandidate: ${e.message}`);
        }
      } else if (cand !== null) {
        entry.iceQueue.push(cand);
      }
    }
  }

  // ---- Project & Call Actions -----------------------------------------------
  async function loadProjects() {
    const res = await rpc("LIST_PROJECTS", {});
    projects = res.projects || [];
    const sel = $("projectSelect");
    sel.innerHTML = "";
    if (projects.length === 0) {
      sel.innerHTML = '<option value="">No projects yet (create one in CLI)</option>';
      selectedProjectId = 0;
      activeCall = null;
      $("activeCallInfo").textContent = "Join or create a project first.";
      updateButtons();
      return;
    }
    for (const p of projects) {
      const opt = document.createElement("option");
      opt.value = String(p.project_id);
      opt.textContent = `#${p.project_id} — ${p.name} (${p.member_role})`;
      sel.appendChild(opt);
    }
    if (!projects.some((p) => p.project_id === selectedProjectId)) {
      selectedProjectId = projects[0].project_id;
    }
    sel.value = String(selectedProjectId);
    await refreshActiveCall();
  }

  async function refreshActiveCall() {
    if (!selectedProjectId) return;
    const res = await rpc("GET_ACTIVE_CALL", { project_id: selectedProjectId });
    activeCall = res.call || null;
    if (activeCall) {
      const names = (activeCall.participants || []).map((p) => p.username).join(", ") || "none yet";
      $("activeCallInfo").textContent =
        `Active call #${activeCall.call_id} (room ${activeCall.sfu_room_id || "relay"}) — participants: ${names}`;
    } else {
      $("activeCallInfo").textContent = `No active call in project #${selectedProjectId}. Click Start Call to begin.`;
    }
    updateButtons();
  }

  // ---- Button Event Listeners -----------------------------------------------
  $("btnRegister").onclick = async () => {
    try {
      const username = $("username").value.trim();
      const password = $("password").value;
      await rpc("REGISTER", { username, password });
      logProto("INFO", `Registered '${username}'. Click Login to continue.`);
    } catch (e) {
      alert(e.message);
    }
  };

  $("btnLogin").onclick = async () => {
    try {
      const username = $("username").value.trim();
      const password = $("password").value;
      const data = await rpc("LOGIN", { username, password });
      me = { user_id: data.user_id, username: data.username };
      updateButtons();
      await loadProjects();
    } catch (e) {
      alert(e.message);
    }
  };

  $("btnLogout").onclick = async () => {
    try {
      cleanupCallLocally();
      await rpc("LOGOUT", {});
    } catch {}
    me = null;
    projects = [];
    selectedProjectId = 0;
    activeCall = null;
    $("projectSelect").innerHTML = '<option value="">Log in to load projects</option>';
    $("activeCallInfo").textContent = "Logged out.";
    updateButtons();
  };

  $("projectSelect").onchange = async (e) => {
    selectedProjectId = Number(e.target.value) || 0;
    await refreshActiveCall();
  };

  $("btnRefreshProjects").onclick = () => loadProjects().catch((e) => alert(e.message));

  $("btnStartCall").onclick = async () => {
    try {
      await acquireLocalMedia();
      const data = await rpc("CREATE_CALL", {
        project_id: selectedProjectId,
        operation_id: uuidV4(),
      });
      callState = {
        callId: data.call_id,
        projectId: selectedProjectId,
        myPcId: data.pc_id,
        sfuRoomId: data.sfu_room_id || "",
        iceServers: data.ice_servers,
      };
      $("stageHint").textContent = `Waiting for project #${selectedProjectId} members to join call #${data.call_id}...`;
      updateButtons();
    } catch (e) {
      stopLocalMedia();
      alert(e.message);
    }
  };

  $("btnJoinCall").onclick = async () => {
    if (!activeCall) return;
    try {
      await acquireLocalMedia();
      const data = await rpc("JOIN_CALL", { call_id: activeCall.call_id });
      callState = {
        callId: data.call_id,
        projectId: selectedProjectId,
        myPcId: data.pc_id,
        sfuRoomId: data.sfu_room_id || "",
        iceServers: data.ice_servers,
      };
      updateButtons();
      $("stageHint").textContent = `Connected to call #${data.call_id} as ${data.pc_id}`;

      // Deterministic glare-free mesh: new joiner sends Offers to all existing participants.
      for (const p of data.participants || []) {
        if (p.pc_id && p.pc_id !== callState.myPcId) {
          peerNames.set(p.pc_id, p.username);
          await startOfferTo(p.pc_id, p.username);
        }
      }
    } catch (e) {
      cleanupCallLocally();
      alert(e.message);
    }
  };

  $("btnLeaveCall").onclick = async () => {
    if (!callState) return;
    const cid = callState.callId;
    cleanupCallLocally();
    try {
      await rpc("LEAVE_CALL", { call_id: cid });
    } catch {}
    await refreshActiveCall().catch(() => {});
  };

  $("btnEndCall").onclick = async () => {
    if (!callState) return;
    const cid = callState.callId;
    try {
      await rpc("END_CALL", { call_id: cid });
      cleanupCallLocally();
      await refreshActiveCall().catch(() => {});
    } catch (e) {
      alert(e.message);
    }
  };

  $("btnMute").onclick = () => {
    if (!localStream) return;
    micMuted = !micMuted;
    localStream.getAudioTracks().forEach((t) => (t.enabled = !micMuted));
    $("btnMute").textContent = micMuted ? "Unmute Mic" : "Mute Mic";
  };

  $("btnCam").onclick = () => {
    if (!localStream) return;
    camOff = !camOff;
    localStream.getVideoTracks().forEach((t) => (t.enabled = !camOff));
    $("btnCam").textContent = camOff ? "Camera On" : "Camera Off";
  };

  $("btnClearLog").onclick = () => {
    $("protoLog").textContent = "";
  };

  connectWs();
})();
