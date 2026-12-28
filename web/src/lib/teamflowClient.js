// Core TeamFlow main-socket WebSocket client:
// - Request/response correlation (id 1..2^53-1) + automatic UUID v4 operation_id
// - Unaltered M1/M2-grade wire frame logging ([SEND]/[RECV] with true UTF-8 byte lengths)
// - Idle PING (30 s), timeout (90 s), exponential-backoff auto-reconnect + auto re-LOGIN

import { MUTATION_TYPES, defaultWsUrl, utf8ByteLength, utcNowMs, uuidv4 } from './protocol';

export class TeamFlowError extends Error {
  constructor(code, message, rawFrame = null) {
    super(message || code);
    this.name = 'TeamFlowError';
    this.code = code || 'INTERNAL_ERROR';
    this.rawFrame = rawFrame;
  }
}

const MAX_LOGS = 1500;
const PING_IDLE_MS = 30_000;
const PING_TIMEOUT_MS = 90_000;

export class TeamFlowClient {
  constructor(wsUrl = defaultWsUrl()) {
    this.wsUrl = wsUrl;
    this.ws = null;
    this.nextReqId = 1;
    this.pending = new Map(); // id -> { resolve, reject, type }
    this.eventListeners = new Set();
    this.stateListeners = new Set();
    this.logListeners = new Set();

    this.logs = [];
    this.nextLogSeq = 1;
    this.nextFileSockSeq = 1;
    this.connState = 'disconnected'; // 'connecting' | 'connected' | 'reconnecting' | 'disconnected'
    this.lastActivityAt = Date.now();
    this.pingInFlight = false;
    this.reconnectAttempts = 0;
    this.reconnectTimer = null;
    this.livenessTimer = null;
    this.shouldReconnect = true;
    this.savedCredentials = null; // { username, password } in memory for auto re-LOGIN on reconnect
    this.onReconnectedCallback = null;
    this.connectWaiters = [];
  }

  // ---- Subscriptions ------------------------------------------------------

  onEvent(fn) {
    this.eventListeners.add(fn);
    return () => this.eventListeners.delete(fn);
  }

  onStateChange(fn) {
    this.stateListeners.add(fn);
    fn(this.connState);
    return () => this.stateListeners.delete(fn);
  }

  onLog(fn) {
    this.logListeners.add(fn);
    return () => this.logListeners.delete(fn);
  }

  setOnReconnected(fn) {
    this.onReconnectedCallback = fn;
  }

  _setState(next) {
    if (this.connState === next) return;
    this.connState = next;
    for (const fn of this.stateListeners) {
      try {
        fn(next);
      } catch {
        // ignore subscriber errors
      }
    }
  }

  // ---- Wire & Info Logging (M1/M2 standard) -------------------------------

  addLog({ socket = 'MAIN', dir = 'INFO', len = 0, raw = '', parsed = null, message = '' }) {
    let summary = message;
    let frameType = '';
    let isError = dir === 'ERROR';

    if (parsed && typeof parsed === 'object') {
      if (parsed.kind === 'REQ') {
        frameType = parsed.type || 'REQ';
        summary = `REQ #${parsed.id} ${frameType}`;
      } else if (parsed.kind === 'RES') {
        const pendingInfo = this._lastReqTypeById?.get(parsed.id);
        frameType = pendingInfo || 'RES';
        if (parsed.status === 'ERROR') {
          isError = true;
          summary = `RES #${parsed.id} ERROR ${parsed.error?.code || ''}: ${parsed.error?.message || ''}`;
        } else {
          summary = `RES #${parsed.id} OK${pendingInfo ? ` (${pendingInfo})` : ''}`;
        }
      } else if (parsed.kind === 'EVENT') {
        frameType = parsed.type || 'EVENT';
        if (frameType === 'PROTOCOL_ERROR' || frameType === 'TRANSFER_FAILED' || frameType === 'CALL_ERROR') {
          isError = true;
        }
        summary = `EVENT ${frameType}`;
      }
    }

    const entry = {
      seq: this.nextLogSeq++,
      ts: utcNowMs(),
      socket,
      dir,
      len,
      raw,
      parsed,
      frameType,
      summary,
      isError,
    };

    this.logs.push(entry);
    if (this.logs.length > MAX_LOGS) {
      this.logs.splice(0, this.logs.length - MAX_LOGS);
    }
    for (const fn of this.logListeners) {
      try {
        fn(entry, this.logs);
      } catch {
        // ignore
      }
    }
    return entry;
  }

  clearLogs() {
    this.logs = [];
    for (const fn of this.logListeners) {
      try {
        fn(null, this.logs);
      } catch {
        // ignore
      }
    }
  }

  allocateFileSocketLabel() {
    return `FILE#${this.nextFileSockSeq++}`;
  }

  // ---- Connection & Reconnect Lifecycle -----------------------------------

  connect() {
    this.shouldReconnect = true;
    if (this.ws && (this.ws.readyState === WebSocket.OPEN || this.ws.readyState === WebSocket.CONNECTING)) {
      return this.waitUntilOpen();
    }
    if (this.reconnectTimer) {
      clearTimeout(this.reconnectTimer);
      this.reconnectTimer = null;
    }

    const isRetry = this.reconnectAttempts > 0;
    this._setState(isRetry ? 'reconnecting' : 'connecting');
    this.addLog({
      socket: 'MAIN',
      dir: 'INFO',
      message: `${isRetry ? 'Reconnecting' : 'Connecting'} to ${this.wsUrl}`,
    });

    const ws = new WebSocket(this.wsUrl);
    this.ws = ws;
    if (!this._lastReqTypeById) this._lastReqTypeById = new Map();

    ws.onopen = async () => {
      if (this.ws !== ws) return;
      const wasReconnect = this.reconnectAttempts > 0;
      this.reconnectAttempts = 0;
      this.lastActivityAt = Date.now();
      this.pingInFlight = false;
      this._setState('connected');
      this.addLog({
        socket: 'MAIN',
        dir: 'INFO',
        message: wasReconnect ? 'Reconnected to TeamFlow server' : 'Connected to TeamFlow server',
      });
      this._startLivenessLoop();
      this._flushConnectWaiters(null);

      if (wasReconnect && this.savedCredentials) {
        try {
          this.addLog({
            socket: 'MAIN',
            dir: 'INFO',
            message: `Auto re-LOGIN as ${this.savedCredentials.username} and catch-up resync`,
          });
          const res = await this.request('LOGIN', {
            username: this.savedCredentials.username,
            password: this.savedCredentials.password,
          });
          if (this.onReconnectedCallback) {
            await this.onReconnectedCallback(res);
          }
        } catch (err) {
          this.addLog({
            socket: 'MAIN',
            dir: 'ERROR',
            message: `Auto re-LOGIN failed: ${err.message}`,
          });
        }
      }
    };

    ws.onmessage = (ev) => {
      if (this.ws !== ws) return;
      this.lastActivityAt = Date.now();
      const raw = typeof ev.data === 'string' ? ev.data : '';
      let parsed = null;
      try {
        parsed = JSON.parse(raw);
      } catch {
        // non-JSON frame
      }
      this.addLog({
        socket: 'MAIN',
        dir: 'RECV',
        len: utf8ByteLength(raw),
        raw,
        parsed,
      });

      if (!parsed || typeof parsed !== 'object') return;
      if (parsed.kind === 'RES') {
        const entry = this.pending.get(parsed.id);
        if (entry) {
          this.pending.delete(parsed.id);
          if (parsed.status === 'OK') {
            entry.resolve(parsed.data || {});
          } else {
            const code = parsed.error?.code || 'ERROR';
            const message = parsed.error?.message || code;
            entry.reject(new TeamFlowError(code, message, parsed));
          }
        }
        return;
      }
      if (parsed.kind === 'EVENT') {
        for (const fn of this.eventListeners) {
          try {
            fn(parsed);
          } catch {
            // keep event delivery resilient
          }
        }
      }
    };

    ws.onerror = () => {
      if (this.ws !== ws) return;
      this.addLog({
        socket: 'MAIN',
        dir: 'ERROR',
        message: 'WebSocket transport error',
      });
    };

    ws.onclose = (ev) => {
      if (this.ws !== ws) return;
      this._stopLivenessLoop();
      this.ws = null;
      this.pingInFlight = false;
      this._rejectAllPending(new TeamFlowError('DISCONNECTED', 'Connection closed'));
      this._flushConnectWaiters(new TeamFlowError('DISCONNECTED', 'Connection closed'));

      this.addLog({
        socket: 'MAIN',
        dir: 'INFO',
        message: `Main socket closed (code=${ev.code || 1006})`,
      });

      if (this.shouldReconnect) {
        this._scheduleReconnect();
      } else {
        this._setState('disconnected');
      }
    };

    return this.waitUntilOpen();
  }

  waitUntilOpen(timeoutMs = 8000) {
    if (this.ws && this.ws.readyState === WebSocket.OPEN) {
      return Promise.resolve();
    }
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        reject(new TeamFlowError('TIMEOUT', 'Timed out connecting to server'));
      }, timeoutMs);
      this.connectWaiters.push({
        resolve: () => {
          clearTimeout(timer);
          resolve();
        },
        reject: (err) => {
          clearTimeout(timer);
          reject(err);
        },
      });
    });
  }

  _flushConnectWaiters(err) {
    const waiters = this.connectWaiters.splice(0, this.connectWaiters.length);
    for (const w of waiters) {
      if (err) w.reject(err);
      else w.resolve();
    }
  }

  _rejectAllPending(err) {
    for (const [, entry] of this.pending) {
      entry.reject(err);
    }
    this.pending.clear();
  }

  _scheduleReconnect() {
    this.reconnectAttempts += 1;
    const delayMs = Math.min(1000 * 2 ** (this.reconnectAttempts - 1), 10_000);
    this._setState('reconnecting');
    this.addLog({
      socket: 'MAIN',
      dir: 'INFO',
      message: `Scheduling reconnect attempt #${this.reconnectAttempts} in ${(delayMs / 1000).toFixed(0)}s`,
    });
    this.reconnectTimer = setTimeout(() => {
      this.reconnectTimer = null;
      if (this.shouldReconnect) this.connect().catch(() => {});
    }, delayMs);
  }

  _startLivenessLoop() {
    this._stopLivenessLoop();
    this.livenessTimer = setInterval(() => {
      if (!this.ws || this.ws.readyState !== WebSocket.OPEN) return;
      const idleMs = Date.now() - this.lastActivityAt;
      if (idleMs >= PING_TIMEOUT_MS) {
        this.addLog({
          socket: 'MAIN',
          dir: 'ERROR',
          message: 'Server silent >90s, forcing reconnect',
        });
        try {
          this.ws.close();
        } catch {
          // ignore
        }
        return;
      }
      if (idleMs >= PING_IDLE_MS && !this.pingInFlight) {
        this.pingInFlight = true;
        this.request('PING', {})
          .catch(() => {})
          .finally(() => {
            this.pingInFlight = false;
          });
      }
    }, 5000);
  }

  _stopLivenessLoop() {
    if (this.livenessTimer) {
      clearInterval(this.livenessTimer);
      this.livenessTimer = null;
    }
  }

  disconnect() {
    this.shouldReconnect = false;
    this.savedCredentials = null;
    if (this.reconnectTimer) {
      clearTimeout(this.reconnectTimer);
      this.reconnectTimer = null;
    }
    this._stopLivenessLoop();
    if (this.ws) {
      try {
        this.ws.close(1000, 'client disconnect');
      } catch {
        // ignore
      }
      this.ws = null;
    }
    this._setState('disconnected');
  }

  // ---- RPC ----------------------------------------------------------------

  async request(type, data = {}, options = {}) {
    if (!this.ws || this.ws.readyState !== WebSocket.OPEN) {
      await this.connect();
    }
    const payload = { ...data };
    if (MUTATION_TYPES.has(type) && !payload.operation_id) {
      payload.operation_id = options.operationId || uuidv4();
    }

    const id = this.nextReqId++;
    const frame = { kind: 'REQ', id, type, data: payload };
    const raw = JSON.stringify(frame);

    if (!this._lastReqTypeById) this._lastReqTypeById = new Map();
    this._lastReqTypeById.set(id, type);
    if (this._lastReqTypeById.size > 400) {
      const oldest = this._lastReqTypeById.keys().next().value;
      this._lastReqTypeById.delete(oldest);
    }

    this.addLog({
      socket: 'MAIN',
      dir: 'SEND',
      len: utf8ByteLength(raw),
      raw,
      parsed: frame,
    });

    const timeoutMs = options.timeoutMs ?? 20_000;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        if (this.pending.delete(id)) {
          reject(new TeamFlowError('TIMEOUT', `${type} timed out`));
        }
      }, timeoutMs);

      this.pending.set(id, {
        type,
        resolve: (resData) => {
          clearTimeout(timer);
          resolve(resData);
        },
        reject: (err) => {
          clearTimeout(timer);
          reject(err);
        },
      });

      try {
        this.ws.send(raw);
      } catch (err) {
        clearTimeout(timer);
        this.pending.delete(id);
        reject(new TeamFlowError('SEND_FAILED', err.message));
      }
    });
  }

  async login(username, password) {
    const res = await this.request('LOGIN', { username, password });
    this.savedCredentials = { username, password };
    return res;
  }

  async logout() {
    this.savedCredentials = null;
    try {
      await this.request('LOGOUT', {});
    } catch {
      // ignore if already disconnected
    }
  }
}
