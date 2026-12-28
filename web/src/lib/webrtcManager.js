// Glare-free P2P mesh WebRTC manager wired directly to TeamFlow's
// CREATE_CALL / JOIN_CALL / LEAVE_CALL / END_CALL / RTC_DESCRIPTION / ICE_CANDIDATE protocol.

export class WebRtcManager {
  constructor(client, onChange) {
    this.client = client;
    this.onChange = onChange;

    this.callId = null;
    this.projectId = null;
    this.localPcId = null;
    this.sfuRoomId = null;
    this.iceServers = [{ urls: 'stun:stun.l.google.com:19302' }];

    this.localStream = null;
    this.syntheticTimer = null;
    this.syntheticAudioCtx = null;
    this.mediaMode = 'webcam'; // 'webcam' | 'synthetic'
    this.micEnabled = true;
    this.camEnabled = true;

    this.peers = new Map(); // remotePcId -> { pc, userId, username, pcId, stream, iceState, connState, pendingIce }
    this.negSeq = 1;
  }

  getSnapshot() {
    return {
      inCall: this.callId !== null,
      callId: this.callId,
      projectId: this.projectId,
      localPcId: this.localPcId,
      sfuRoomId: this.sfuRoomId,
      localStream: this.localStream,
      mediaMode: this.mediaMode,
      micEnabled: this.micEnabled,
      camEnabled: this.camEnabled,
      peers: Array.from(this.peers.values()).map((p) => ({
        pcId: p.pcId,
        userId: p.userId,
        username: p.username,
        stream: p.stream,
        iceState: p.iceState,
        connState: p.connState,
      })),
    };
  }

  _emit() {
    if (this.onChange) this.onChange(this.getSnapshot());
  }

  async ensureMedia(preferSynthetic, label) {
    if (this.localStream) return this.localStream;

    if (!preferSynthetic && navigator.mediaDevices && navigator.mediaDevices.getUserMedia) {
      try {
        this.localStream = await navigator.mediaDevices.getUserMedia({ video: true, audio: true });
        this.mediaMode = 'webcam';
        this.micEnabled = true;
        this.camEnabled = true;
        this._emit();
        return this.localStream;
      } catch (err) {
        this.client.addLog({
          socket: 'MAIN',
          dir: 'INFO',
          message: `Camera/mic unavailable (${err.message}); falling back to synthetic test camera`,
        });
      }
    }

    this.localStream = this._createSyntheticStream(label || 'TeamFlow');
    this.mediaMode = 'synthetic';
    this.micEnabled = true;
    this.camEnabled = true;
    this._emit();
    return this.localStream;
  }

  _createSyntheticStream(label) {
    const canvas = document.createElement('canvas');
    canvas.width = 640;
    canvas.height = 360;
    const ctx = canvas.getContext('2d');
    let frame = 0;

    const draw = () => {
      frame += 1;
      ctx.fillStyle = '#091E42';
      ctx.fillRect(0, 0, canvas.width, canvas.height);

      // Subtle blue geometric motion bar
      const x = ((frame * 3) % (canvas.width + 160)) - 160;
      ctx.fillStyle = '#0052CC';
      ctx.fillRect(x, 0, 140, 6);

      ctx.strokeStyle = 'rgba(222, 235, 255, 0.16)';
      ctx.lineWidth = 1;
      for (let gx = 40; gx < canvas.width; gx += 40) {
        ctx.beginPath();
        ctx.moveTo(gx, 0);
        ctx.lineTo(gx, canvas.height);
        ctx.stroke();
      }

      ctx.fillStyle = '#FFFFFF';
      ctx.font = '600 26px -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif';
      ctx.fillText(label, 32, 68);

      ctx.fillStyle = '#B3D4FF';
      ctx.font = '500 14px ui-monospace, SFMono-Regular, Consolas, monospace';
      ctx.fillText(`SYNTHETIC TEST CAMERA  |  ${new Date().toISOString().slice(11, 19)} UTC`, 32, 102);

      // Animated indicator circle
      const cx = 320 + Math.cos(frame * 0.05) * 140;
      const cy = 225 + Math.sin(frame * 0.08) * 48;
      ctx.fillStyle = '#2684FF';
      ctx.beginPath();
      ctx.arc(cx, cy, 24, 0, Math.PI * 2);
      ctx.fill();
      ctx.fillStyle = '#FFFFFF';
      ctx.font = '700 12px sans-serif';
      ctx.fillText('LIVE', cx - 14, cy + 4);
    };

    draw();
    this.syntheticTimer = setInterval(draw, 66);
    const stream = canvas.captureStream(15);

    try {
      const AudioCtx = window.AudioContext || window.webkitAudioContext;
      if (AudioCtx) {
        const audioCtx = new AudioCtx();
        const osc = audioCtx.createOscillator();
        const gain = audioCtx.createGain();
        const dest = audioCtx.createMediaStreamDestination();
        osc.frequency.value = 260;
        gain.gain.value = 0.0005; // quiet live RTP audio packets without annoying speakers
        osc.connect(gain);
        gain.connect(dest);
        osc.start();
        this.syntheticAudioCtx = audioCtx;
        for (const track of dest.stream.getAudioTracks()) {
          stream.addTrack(track);
        }
      }
    } catch {
      // video-only fallback is still valid WebRTC
    }
    return stream;
  }

  toggleMic() {
    if (!this.localStream) return;
    this.micEnabled = !this.micEnabled;
    for (const t of this.localStream.getAudioTracks()) {
      t.enabled = this.micEnabled;
    }
    this._emit();
  }

  toggleCam() {
    if (!this.localStream) return;
    this.camEnabled = !this.camEnabled;
    for (const t of this.localStream.getVideoTracks()) {
      t.enabled = this.camEnabled;
    }
    this._emit();
  }

  async enterCall({ callId, projectId, pcId, sfuRoomId, iceServers, participants, preferSynthetic, username }) {
    this.teardown();
    await this.ensureMedia(preferSynthetic, username);

    this.callId = callId;
    this.projectId = projectId;
    this.localPcId = pcId;
    this.sfuRoomId = sfuRoomId || null;
    if (Array.isArray(iceServers) && iceServers.length > 0) {
      this.iceServers = iceServers;
    }
    this._emit();

    if (Array.isArray(participants)) {
      for (const p of participants) {
        if (!p.pc_id || p.pc_id === this.localPcId) continue;
        // Glare-free deterministic rule: higher pc_id initiates offer.
        if (this.localPcId > p.pc_id) {
          await this._initiateOffer(p.pc_id, p.user_id, p.username);
        } else {
          this._ensurePeer(p.pc_id, p.user_id, p.username);
        }
      }
    }
  }

  async handleParticipantJoined(data) {
    if (!this.callId || data.call_id !== this.callId) return;
    if (!data.pc_id || data.pc_id === this.localPcId) return;
    if (this.localPcId > data.pc_id) {
      await this._initiateOffer(data.pc_id, data.user_id, data.username);
    } else {
      this._ensurePeer(data.pc_id, data.user_id, data.username);
    }
  }

  handleParticipantLeft(data) {
    if (!this.callId || data.call_id !== this.callId) return;
    if (data.pc_id) {
      this._removePeer(data.pc_id);
    }
  }

  handleCallEnded(data) {
    if (this.callId && data.call_id === this.callId) {
      this.teardown();
    }
  }

  _ensurePeer(remotePcId, userId, username) {
    let entry = this.peers.get(remotePcId);
    if (entry) {
      if (username && !entry.username) {
        entry.username = username;
        this._emit();
      }
      return entry;
    }

    const pc = new RTCPeerConnection({ iceServers: this.iceServers });
    const stream = new MediaStream();
    entry = {
      pc,
      pcId: remotePcId,
      userId: userId || null,
      username: username || `User #${userId || '?'}`,
      stream,
      iceState: pc.iceConnectionState || 'new',
      connState: pc.connectionState || 'new',
      pendingIce: [],
      negotiationId: `neg-${this.negSeq++}`,
    };
    this.peers.set(remotePcId, entry);

    if (this.localStream) {
      for (const track of this.localStream.getTracks()) {
        pc.addTrack(track, this.localStream);
      }
    }

    pc.ontrack = (ev) => {
      if (ev.streams && ev.streams[0]) {
        for (const t of ev.streams[0].getTracks()) {
          if (!entry.stream.getTracks().some((x) => x.id === t.id)) {
            entry.stream.addTrack(t);
          }
        }
      } else if (ev.track) {
        entry.stream.addTrack(ev.track);
      }
      this._emit();
    };

    pc.onicecandidate = (ev) => {
      if (!this.callId || !this.localPcId) return;
      const candPayload = ev.candidate
        ? {
            candidate: ev.candidate.candidate,
            sdpMid: ev.candidate.sdpMid,
            sdpMLineIndex: ev.candidate.sdpMLineIndex,
          }
        : null;
      this.client
        .request('ICE_CANDIDATE', {
          call_id: this.callId,
          pc_id: this.localPcId,
          target_pc_id: remotePcId,
          negotiation_id: entry.negotiationId,
          candidate: candPayload,
        })
        .catch(() => {});
    };

    pc.oniceconnectionstatechange = () => {
      entry.iceState = pc.iceConnectionState;
      this._emit();
    };

    pc.onconnectionstatechange = () => {
      entry.connState = pc.connectionState;
      this._emit();
    };

    this._emit();
    return entry;
  }

  async _initiateOffer(remotePcId, userId, username) {
    const entry = this._ensurePeer(remotePcId, userId, username);
    const offer = await entry.pc.createOffer();
    await entry.pc.setLocalDescription(offer);
    await this.client.request('RTC_DESCRIPTION', {
      call_id: this.callId,
      pc_id: this.localPcId,
      target_pc_id: remotePcId,
      negotiation_id: entry.negotiationId,
      description: { type: offer.type, sdp: offer.sdp },
    });
  }

  async handleRemoteDescription(data, lookupUsername) {
    if (!this.callId || data.call_id !== this.callId) return;
    const remotePcId = data.pc_id;
    const desc = data.description;
    if (!remotePcId || !desc) return;

    const name = lookupUsername ? lookupUsername(data.from_user_id) : null;
    const entry = this._ensurePeer(remotePcId, data.from_user_id, name);
    if (data.negotiation_id) entry.negotiationId = data.negotiation_id;

    await entry.pc.setRemoteDescription(new RTCSessionDescription(desc));

    const queued = entry.pendingIce.splice(0, entry.pendingIce.length);
    for (const c of queued) {
      try {
        await entry.pc.addIceCandidate(c ? new RTCIceCandidate(c) : null);
      } catch {
        // ignore stale ICE
      }
    }

    if (desc.type === 'offer') {
      const answer = await entry.pc.createAnswer();
      await entry.pc.setLocalDescription(answer);
      await this.client.request('RTC_DESCRIPTION', {
        call_id: this.callId,
        pc_id: this.localPcId,
        target_pc_id: remotePcId,
        negotiation_id: entry.negotiationId,
        description: { type: answer.type, sdp: answer.sdp },
      });
    }
  }

  async handleRemoteIce(data, lookupUsername) {
    if (!this.callId || data.call_id !== this.callId) return;
    const remotePcId = data.pc_id;
    if (!remotePcId) return;

    const name = lookupUsername ? lookupUsername(data.from_user_id) : null;
    const entry = this._ensurePeer(remotePcId, data.from_user_id, name);
    const cand = data.candidate;
    if (!entry.pc.remoteDescription) {
      entry.pendingIce.push(cand);
      return;
    }
    try {
      await entry.pc.addIceCandidate(cand ? new RTCIceCandidate(cand) : null);
    } catch {
      // ignore invalid or end-of-candidates race
    }
  }

  _removePeer(remotePcId) {
    const entry = this.peers.get(remotePcId);
    if (!entry) return;
    try {
      entry.pc.close();
    } catch {
      // ignore
    }
    this.peers.delete(remotePcId);
    this._emit();
  }

  teardown() {
    for (const [, entry] of this.peers) {
      try {
        entry.pc.close();
      } catch {
        // ignore
      }
    }
    this.peers.clear();

    if (this.syntheticTimer) {
      clearInterval(this.syntheticTimer);
      this.syntheticTimer = null;
    }
    if (this.syntheticAudioCtx) {
      try {
        this.syntheticAudioCtx.close();
      } catch {
        // ignore
      }
      this.syntheticAudioCtx = null;
    }
    if (this.localStream) {
      for (const t of this.localStream.getTracks()) {
        t.stop();
      }
      this.localStream = null;
    }

    this.callId = null;
    this.projectId = null;
    this.localPcId = null;
    this.sfuRoomId = null;
    this.micEnabled = true;
    this.camEnabled = true;
    this._emit();
  }
}
