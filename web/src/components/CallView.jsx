import React, { useEffect, useRef, useState } from 'react';
import {
  Camera,
  Mic,
  MicOff,
  PhoneCall,
  PhoneOff,
  RefreshCw,
  Square,
  Users,
  Video,
  VideoOff,
} from 'lucide-react';
import { avatarTone, initialsOf } from '../lib/protocol';

function VideoTile({ stream, title, subtitle, iceState, muted }) {
  const videoRef = useRef(null);

  useEffect(() => {
    const el = videoRef.current;
    if (!el) return;
    el.srcObject = stream || null;
  }, [stream]);

  return (
    <div className="video-tile">
      <video ref={videoRef} autoPlay playsInline muted={muted} />
      <div className="video-tile-overlay">
        <span className="video-name-pill">
          {title}
          {subtitle ? ` · ${subtitle}` : ''}
        </span>
        {iceState && (
          <span className={`video-ice-pill ${iceState === 'connected' || iceState === 'completed' ? 'connected' : ''}`}>
            ICE: {iceState}
          </span>
        )}
      </div>
    </div>
  );
}

export default function CallView({
  project,
  user,
  activeCall,
  rtcState,
  onRefreshCall,
  onStartCall,
  onJoinCall,
  onLeaveCall,
  onEndCall,
  onToggleMic,
  onToggleCam,
}) {
  const [preferSynthetic, setPreferSynthetic] = useState(false);
  const [busy, setBusy] = useState(false);
  const isOwner = project.member_role === 'OWNER';
  const inThisCall = rtcState.inCall && activeCall && rtcState.callId === activeCall.call_id;

  async function runAction(fn) {
    setBusy(true);
    try {
      await fn();
    } finally {
      setBusy(false);
    }
  }

  return (
    <div style={{ display: 'flex', flexDirection: 'column', height: '100%' }}>
      <div className="page-header">
        <div className="breadcrumb">
          <span>Projects</span>
          <span>/</span>
          <span>{project.name}</span>
        </div>
        <div className="page-title-row">
          <div style={{ display: 'flex', alignItems: 'center', gap: 10 }}>
            <h1 className="page-title">Video Call</h1>
            {activeCall ? (
              <span className="lozenge lozenge-done">Active · Call #{activeCall.call_id}</span>
            ) : (
              <span className="lozenge lozenge-todo">No active call</span>
            )}
            {activeCall?.sfu_room_id && (
              <span className="version-pill">room: {activeCall.sfu_room_id}</span>
            )}
          </div>

          <div className="toolbar-group">
            <label
              style={{
                display: 'inline-flex',
                alignItems: 'center',
                gap: 6,
                fontSize: 12,
                color: 'var(--ink-secondary)',
                padding: '4px 8px',
                border: '1px solid var(--border)',
                borderRadius: 'var(--radius-sm)',
                background: 'var(--bg-surface)',
              }}
              title="Use generated animated canvas + audio stream when testing without a physical webcam"
            >
              <input
                type="checkbox"
                checked={preferSynthetic}
                disabled={inThisCall}
                onChange={(e) => setPreferSynthetic(e.target.checked)}
              />
              <Camera size={13} />
              Synthetic test camera
            </label>

            <button type="button" className="btn btn-secondary btn-sm" onClick={onRefreshCall}>
              <RefreshCw size={13} /> Check status
            </button>
          </div>
        </div>
      </div>

      <div className="page-content" style={{ flex: 1, minHeight: 0 }}>
        <div className="call-layout">
          <div className="call-stage-card">
            <div className="call-video-area">
              {!inThisCall ? (
                <div style={{ gridColumn: '1 / -1', textAlign: 'center', color: '#deebff', padding: 36 }}>
                  <Video size={40} style={{ opacity: 0.85, marginBottom: 10 }} />
                  <div style={{ fontSize: 17, fontWeight: 600, marginBottom: 6 }}>
                    {activeCall
                      ? `Call #${activeCall.call_id} is live in ${project.name}`
                      : `Ready to start a WebRTC call in ${project.name}`}
                  </div>
                  <div style={{ fontSize: 13, color: '#b3d4ff', maxWidth: 460, margin: '0 auto 18px' }}>
                    Signaling (SDP & ICE) runs over TeamFlow&apos;s framed TCP/TLS protocol via the WebSocket bridge;
                    media streams peer-to-peer over WebRTC SRTP.
                  </div>
                  {activeCall ? (
                    <button
                      type="button"
                      className="btn btn-primary"
                      disabled={busy}
                      onClick={() => runAction(() => onJoinCall(activeCall.call_id, preferSynthetic))}
                    >
                      <PhoneCall size={15} /> {busy ? 'Joining...' : `Join Call #${activeCall.call_id}`}
                    </button>
                  ) : (
                    <button
                      type="button"
                      className="btn btn-primary"
                      disabled={busy}
                      onClick={() => runAction(() => onStartCall(preferSynthetic))}
                    >
                      <PhoneCall size={15} /> {busy ? 'Starting...' : 'Start Call'}
                    </button>
                  )}
                </div>
              ) : (
                <>
                  <VideoTile
                    stream={rtcState.localStream}
                    title={`${user.username} (You)`}
                    subtitle={rtcState.localPcId}
                    iceState={rtcState.mediaMode}
                    muted
                  />
                  {rtcState.peers.map((p) => (
                    <VideoTile
                      key={p.pcId}
                      stream={p.stream}
                      title={p.username}
                      subtitle={p.pcId}
                      iceState={p.iceState}
                      muted={false}
                    />
                  ))}
                </>
              )}
            </div>

            <div className="call-controls">
              <div className="toolbar-group">
                {inThisCall && (
                  <>
                    <button
                      type="button"
                      className={`btn btn-sm ${rtcState.micEnabled ? 'btn-secondary' : 'btn-danger-subtle'}`}
                      onClick={onToggleMic}
                    >
                      {rtcState.micEnabled ? <Mic size={14} /> : <MicOff size={14} />}
                      {rtcState.micEnabled ? 'Mute' : 'Unmute'}
                    </button>

                    <button
                      type="button"
                      className={`btn btn-sm ${rtcState.camEnabled ? 'btn-secondary' : 'btn-danger-subtle'}`}
                      onClick={onToggleCam}
                    >
                      {rtcState.camEnabled ? <Video size={14} /> : <VideoOff size={14} />}
                      {rtcState.camEnabled ? 'Camera off' : 'Camera on'}
                    </button>
                  </>
                )}
              </div>

              <div className="toolbar-group">
                {!activeCall && (
                  <button
                    type="button"
                    className="btn btn-primary btn-sm"
                    disabled={busy}
                    onClick={() => runAction(() => onStartCall(preferSynthetic))}
                  >
                    <PhoneCall size={14} /> Start call
                  </button>
                )}

                {activeCall && !inThisCall && (
                  <button
                    type="button"
                    className="btn btn-primary btn-sm"
                    disabled={busy}
                    onClick={() => runAction(() => onJoinCall(activeCall.call_id, preferSynthetic))}
                  >
                    <PhoneCall size={14} /> Join call
                  </button>
                )}

                {inThisCall && (
                  <button
                    type="button"
                    className="btn btn-secondary btn-sm"
                    disabled={busy}
                    onClick={() => runAction(() => onLeaveCall(activeCall.call_id))}
                  >
                    <PhoneOff size={14} /> Leave
                  </button>
                )}

                {activeCall && isOwner && (
                  <button
                    type="button"
                    className="btn btn-danger btn-sm"
                    disabled={busy}
                    onClick={() => runAction(() => onEndCall(activeCall.call_id))}
                  >
                    <Square size={13} /> End call (Owner)
                  </button>
                )}
              </div>
            </div>
          </div>

          <div className="call-side-panel">
            <div className="call-side-head">
              <span style={{ display: 'inline-flex', alignItems: 'center', gap: 6 }}>
                <Users size={13} />
                Participants ({activeCall?.participants?.length || 0})
              </span>
            </div>
            <div style={{ padding: 12, display: 'flex', flexDirection: 'column', gap: 8, overflowY: 'auto' }}>
              {!activeCall || !activeCall.participants || activeCall.participants.length === 0 ? (
                <div style={{ fontSize: 12, color: 'var(--ink-muted)' }}>
                  No active participants yet.
                </div>
              ) : (
                activeCall.participants.map((p) => {
                  const tone = avatarTone(p.user_id);
                  const isSelf = p.pc_id === rtcState.localPcId;
                  return (
                    <div
                      key={p.pc_id}
                      style={{
                        display: 'flex',
                        alignItems: 'center',
                        gap: 8,
                        padding: '6px 8px',
                        borderRadius: 'var(--radius-sm)',
                        border: '1px solid var(--border)',
                        background: isSelf ? 'var(--blue-tint)' : '#fafbfc',
                      }}
                    >
                      <span className="avatar" style={{ width: 26, height: 26, fontSize: 10, background: tone.bg, color: tone.fg }}>
                        {initialsOf(p.username)}
                      </span>
                      <div style={{ minWidth: 0, flex: 1 }}>
                        <div style={{ fontSize: 13, fontWeight: 600 }}>
                          {p.username} {isSelf ? '(You)' : ''}
                        </div>
                        <div className="mono" style={{ fontSize: 11, color: 'var(--ink-muted)' }}>
                          {p.pc_id}
                        </div>
                      </div>
                    </div>
                  );
                })
              )}
            </div>
          </div>
        </div>
      </div>
    </div>
  );
}
