import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { FolderPlus } from 'lucide-react';
import { TeamFlowClient } from './lib/teamflowClient';
import { WebRtcManager } from './lib/webrtcManager';
import AuthScreen from './components/AuthScreen';
import Topbar from './components/Topbar';
import Sidebar from './components/Sidebar';
import BoardView from './components/BoardView';
import GanttView from './components/GanttView';
import ChatView from './components/ChatView';
import DmView from './components/DmView';
import CallView from './components/CallView';
import MembersView from './components/MembersView';
import TaskDrawer from './components/TaskDrawer';
import ProtocolLogDrawer from './components/ProtocolLogDrawer';
import { CreateProjectModal, CreateTaskModal } from './components/TaskModal';

function mergeById(list, incoming, idKey) {
  const map = new Map();
  for (const item of list) map.set(item[idKey], item);
  for (const item of incoming) map.set(item[idKey], item);
  return Array.from(map.values()).sort((a, b) => a[idKey] - b[idKey]);
}

export default function App() {
  const clientRef = useRef(null);
  if (!clientRef.current) {
    clientRef.current = new TeamFlowClient();
  }
  const client = clientRef.current;

  const [connState, setConnState] = useState(client.connState);
  const [logs, setLogs] = useState([]);
  const [logOpen, setLogOpen] = useState(false);

  const [user, setUser] = useState(null); // { user_id, username }
  const [projects, setProjects] = useState([]);
  const [activeProjectId, setActiveProjectId] = useState(null);
  const [activeView, setActiveView] = useState('board'); // board | gantt | chat | dm | call | members

  const [invitations, setInvitations] = useState([]);
  const [membersByProject, setMembersByProject] = useState({});
  const [tasksByProject, setTasksByProject] = useState({});
  const [sprintsByProject, setSprintsByProject] = useState({});
  const [activeSprintByProject, setActiveSprintByProject] = useState({});
  const [chatByProject, setChatByProject] = useState({});
  const [commentsByTask, setCommentsByTask] = useState({});
  const [filesByTask, setFilesByTask] = useState({});
  const [dmByPeer, setDmByPeer] = useState({});
  const [activeDmPeerId, setActiveDmPeerId] = useState(null);
  const [knownUsers, setKnownUsers] = useState({}); // user_id -> username

  const [unreadChatByProject, setUnreadChatByProject] = useState({});
  const [unreadDmByPeer, setUnreadDmByPeer] = useState({});

  const [selectedTaskId, setSelectedTaskId] = useState(null);
  const [conflictMsg, setConflictMsg] = useState('');
  const [showCreateProject, setShowCreateProject] = useState(false);
  const [showCreateTask, setShowCreateTask] = useState(false);

  const [activeCallByProject, setActiveCallByProject] = useState({});
  const [rtcState, setRtcState] = useState({
    inCall: false,
    callId: null,
    projectId: null,
    localPcId: null,
    sfuRoomId: null,
    localStream: null,
    mediaMode: 'webcam',
    micEnabled: true,
    camEnabled: true,
    peers: [],
  });

  const [toasts, setToasts] = useState([]);

  const rtcRef = useRef(null);
  if (!rtcRef.current) {
    rtcRef.current = new WebRtcManager(client, (snap) => setRtcState(snap));
  }
  const rtc = rtcRef.current;

  // Refs to access latest UI state inside event/reconnect callbacks without re-subscribing.
  const stateRef = useRef({});
  stateRef.current = {
    user,
    projects,
    activeProjectId,
    activeView,
    activeDmPeerId,
    chatByProject,
    dmByPeer,
    knownUsers,
  };

  const notify = useCallback((message, tone = 'info') => {
    const id = Date.now() + Math.random();
    setToasts((prev) => [...prev.slice(-3), { id, message, tone }]);
    setTimeout(() => {
      setToasts((prev) => prev.filter((t) => t.id !== id));
    }, 4200);
  }, []);

  const registerUsers = useCallback((pairs) => {
    setKnownUsers((prev) => {
      let changed = false;
      const next = { ...prev };
      for (const [id, name] of pairs) {
        if (id && name && next[id] !== name) {
          next[id] = name;
          changed = true;
        }
      }
      return changed ? next : prev;
    });
  }, []);

  // ---- Loaders ------------------------------------------------------------

  const loadProjects = useCallback(async () => {
    const res = await client.request('LIST_PROJECTS', {});
    const list = res.projects || [];
    setProjects(list);
    setActiveProjectId((curr) => {
      if (curr && list.some((p) => p.project_id === curr)) return curr;
      return list[0]?.project_id ?? null;
    });
    return list;
  }, [client]);

  const loadInvitations = useCallback(async () => {
    const res = await client.request('LIST_INVITATIONS', {});
    setInvitations(res.invitations || []);
  }, [client]);

  const loadProjectMembers = useCallback(
    async (projectId) => {
      const res = await client.request('GET_PROJECT_MEMBERS', { project_id: projectId });
      const list = res.members || [];
      setMembersByProject((prev) => ({ ...prev, [projectId]: list }));
      registerUsers(list.map((m) => [m.user_id, m.username]));
      return list;
    },
    [client, registerUsers],
  );

  const loadProjectTasks = useCallback(
    async (projectId) => {
      const res = await client.request('GET_TASKS', { project_id: projectId });
      setTasksByProject((prev) => ({ ...prev, [projectId]: res.tasks || [] }));
      if (Array.isArray(res.sprints)) {
        setSprintsByProject((prev) => ({ ...prev, [projectId]: res.sprints }));
      }
      if (res.active_sprint) {
        setActiveSprintByProject((prev) => ({ ...prev, [projectId]: res.active_sprint }));
      }
    },
    [client],
  );

  const loadProjectChat = useCallback(
    async (projectId, incremental = false) => {
      const existing = stateRef.current.chatByProject[projectId] || [];
      const afterId = incremental && existing.length ? existing[existing.length - 1].message_id : 0;
      const res = await client.request('GET_CHAT_HISTORY', {
        project_id: projectId,
        after_message_id: afterId,
      });
      const incoming = res.messages || [];
      setChatByProject((prev) => ({
        ...prev,
        [projectId]: incremental ? mergeById(prev[projectId] || [], incoming, 'message_id') : incoming,
      }));
    },
    [client],
  );

  const loadActiveCall = useCallback(
    async (projectId) => {
      const res = await client.request('GET_ACTIVE_CALL', { project_id: projectId });
      setActiveCallByProject((prev) => ({ ...prev, [projectId]: res.call || null }));
    },
    [client],
  );

  const loadProjectBundle = useCallback(
    async (projectId, incremental = false) => {
      if (!projectId) return;
      await Promise.allSettled([
        loadProjectMembers(projectId),
        loadProjectTasks(projectId),
        loadProjectChat(projectId, incremental),
        loadActiveCall(projectId),
      ]);
    },
    [loadProjectMembers, loadProjectTasks, loadProjectChat, loadActiveCall],
  );

  const loadTaskDetails = useCallback(
    async (taskId) => {
      const [taskRes, commRes] = await Promise.all([
        client.request('GET_TASK', { task_id: taskId }),
        client.request('GET_COMMENTS', { task_id: taskId }),
      ]);
      if (taskRes.task) {
        const pid = taskRes.task.project_id;
        setTasksByProject((prev) => ({
          ...prev,
          [pid]: mergeById(prev[pid] || [], [taskRes.task], 'task_id'),
        }));
      }
      if (Array.isArray(taskRes.files)) {
        setFilesByTask((prev) => ({ ...prev, [taskId]: taskRes.files }));
      }
      setCommentsByTask((prev) => ({ ...prev, [taskId]: commRes.comments || [] }));
    },
    [client],
  );

  const loadDmHistory = useCallback(
    async (peerId, incremental = false) => {
      if (!peerId) return;
      const existing = stateRef.current.dmByPeer[peerId] || [];
      const afterId = incremental && existing.length ? existing[existing.length - 1].message_id : 0;
      const res = await client.request('GET_DM_HISTORY', {
        peer_id: peerId,
        after_message_id: afterId,
      });
      const incoming = res.messages || [];
      setDmByPeer((prev) => ({
        ...prev,
        [peerId]: incremental ? mergeById(prev[peerId] || [], incoming, 'message_id') : incoming,
      }));
      const pairs = [];
      for (const m of incoming) {
        pairs.push([m.sender_id, m.sender], [m.recipient_id, m.recipient]);
      }
      registerUsers(pairs);
    },
    [client, registerUsers],
  );

  // ---- Client connection, events & reconnect resync -----------------------

  useEffect(() => {
    const unsubState = client.onStateChange(setConnState);
    const unsubLog = client.onLog((_entry, all) => setLogs([...all]));
    client.connect().catch(() => {});

    client.setOnReconnected(async () => {
      notify('Reconnected — syncing projects, tasks, and missed messages', 'info');
      try {
        await Promise.allSettled([loadProjects(), loadInvitations()]);
        const { activeProjectId: pid, activeDmPeerId: peer } = stateRef.current;
        if (pid) await loadProjectBundle(pid, true);
        if (peer) await loadDmHistory(peer, true);
      } catch {
        // ignore
      }
    });

    const unsubEvents = client.onEvent((ev) => {
      const { type, data = {} } = ev;
      const cur = stateRef.current;
      const lookupName = (uid) => cur.knownUsers[uid] || `User #${uid}`;

      switch (type) {
        case 'INVITATION_CREATED': {
          setInvitations((prev) => {
            const exists = prev.some((i) => i.invitation_id === data.invitation_id);
            return exists ? prev : [data, ...prev];
          });
          notify(`New invitation to "${data.project_name || `Project #${data.project_id}`}"`, 'info');
          break;
        }
        case 'MEMBER_JOINED': {
          if (data.project_id) {
            loadProjectMembers(data.project_id).catch(() => {});
          }
          notify(`User #${data.user_id} joined project #${data.project_id}`, 'info');
          break;
        }
        case 'MEMBER_REMOVED': {
          const pid = data.project_id;
          const uid = data.user_id;
          if (!pid || !uid) break;
          const uname = data.username || lookupName(uid);
          if (cur.user && uid === cur.user.user_id) {
            const removedProj = (cur.projects || []).find((p) => p.project_id === pid);
            if (rtc.projectId === pid) {
              rtc.teardown();
            }
            setProjects((prev) => prev.filter((p) => p.project_id !== pid));
            setMembersByProject((prev) => {
              const next = { ...prev };
              delete next[pid];
              return next;
            });
            setTasksByProject((prev) => {
              const next = { ...prev };
              delete next[pid];
              return next;
            });
            setSprintsByProject((prev) => {
              const next = { ...prev };
              delete next[pid];
              return next;
            });
            setActiveSprintByProject((prev) => {
              const next = { ...prev };
              delete next[pid];
              return next;
            });
            setChatByProject((prev) => {
              const next = { ...prev };
              delete next[pid];
              return next;
            });
            setActiveCallByProject((prev) => {
              const next = { ...prev };
              delete next[pid];
              return next;
            });
            setUnreadChatByProject((prev) => {
              const next = { ...prev };
              delete next[pid];
              return next;
            });
            if (cur.activeProjectId === pid) {
              const remaining = (cur.projects || []).filter((p) => p.project_id !== pid);
              setActiveProjectId(remaining[0]?.project_id ?? null);
              setSelectedTaskId(null);
              if (cur.activeView !== 'dm') {
                setActiveView('board');
              }
            }
            notify(`You were removed from "${removedProj?.name || `Project #${pid}`}"`, 'error');
          } else {
            loadProjectMembers(pid).catch(() => {});
            loadProjectTasks(pid).catch(() => {});
            notify(`${uname} was removed from project #${pid}`, 'info');
          }
          break;
        }
        case 'TASK_CREATED': {
          if (data.task && data.project_id) {
            setTasksByProject((prev) => ({
              ...prev,
              [data.project_id]: mergeById(prev[data.project_id] || [], [data.task], 'task_id'),
            }));
          }
          break;
        }
        case 'TASK_UPDATED': {
          const pid = data.project_id;
          if (!pid) break;
          setTasksByProject((prev) => {
            const list = prev[pid] || [];
            if (data.task) {
              return { ...prev, [pid]: mergeById(list, [data.task], 'task_id') };
            }
            return {
              ...prev,
              [pid]: list.map((t) =>
                t.task_id === data.task_id ? { ...t, status: data.status ?? t.status, version: data.version ?? t.version } : t,
              ),
            };
          });
          break;
        }
        case 'SPRINT_COMPLETED': {
          const pid = data.project_id;
          if (!pid) break;
          if (Array.isArray(data.sprints)) {
            setSprintsByProject((prev) => ({ ...prev, [pid]: data.sprints }));
          }
          if (data.active_sprint) {
            setActiveSprintByProject((prev) => ({ ...prev, [pid]: data.active_sprint }));
          }
          loadProjectTasks(pid).catch(() => {});
          notify(
            `Sprint ${data.completed_sprint} completed → Sprint ${data.active_sprint} active (${data.carried_over_count} carried over)`,
            'info',
          );
          break;
        }
        case 'CHAT_MESSAGE_CREATED': {
          const pid = data.project_id;
          const msg = data.message;
          if (!pid || !msg) break;
          setChatByProject((prev) => ({
            ...prev,
            [pid]: mergeById(prev[pid] || [], [msg], 'message_id'),
          }));
          registerUsers([[msg.sender_id, msg.sender]]);
          if (cur.activeView !== 'chat' || cur.activeProjectId !== pid) {
            setUnreadChatByProject((prev) => ({ ...prev, [pid]: (prev[pid] || 0) + 1 }));
          }
          break;
        }
        case 'DM_RECEIVED': {
          const msg = data.message;
          if (!msg || !cur.user) break;
          const peerId = msg.sender_id === cur.user.user_id ? msg.recipient_id : msg.sender_id;
          setDmByPeer((prev) => ({
            ...prev,
            [peerId]: mergeById(prev[peerId] || [], [msg], 'message_id'),
          }));
          registerUsers([
            [msg.sender_id, msg.sender],
            [msg.recipient_id, msg.recipient],
          ]);
          if (cur.activeView !== 'dm' || cur.activeDmPeerId !== peerId) {
            setUnreadDmByPeer((prev) => ({ ...prev, [peerId]: (prev[peerId] || 0) + 1 }));
            notify(`Direct message from ${msg.sender}`, 'info');
          }
          break;
        }
        case 'COMMENT_ADDED': {
          const tid = data.task_id;
          const comm = data.comment;
          if (!tid || !comm) break;
          setCommentsByTask((prev) => ({
            ...prev,
            [tid]: mergeById(prev[tid] || [], [comm], 'comment_id'),
          }));
          break;
        }
        case 'FILE_ATTACHED': {
          const tid = data.task_id;
          if (!tid || !data.file_id) break;
          const item = {
            file_id: data.file_id,
            task_id: tid,
            name: data.name,
            size_bytes: data.size_bytes,
            hash: data.hash,
            uploader_id: data.uploader_id,
            created_at: new Date().toISOString(),
          };
          setFilesByTask((prev) => ({
            ...prev,
            [tid]: mergeById(prev[tid] || [], [item], 'file_id'),
          }));
          notify(`File attached to TF-${tid}: ${data.name}`, 'info');
          break;
        }
        case 'CALL_STARTED': {
          if (data.project_id) {
            loadActiveCall(data.project_id).catch(() => {});
          }
          notify(`Video call #${data.call_id} started`, 'info');
          break;
        }
        case 'PARTICIPANT_JOINED': {
          if (data.project_id) {
            setActiveCallByProject((prev) => {
              const call = prev[data.project_id];
              if (!call || call.call_id !== data.call_id) return prev;
              const exists = (call.participants || []).some((p) => p.pc_id === data.pc_id);
              if (exists) return prev;
              return {
                ...prev,
                [data.project_id]: {
                  ...call,
                  participants: [...(call.participants || []), data],
                },
              };
            });
          }
          registerUsers([[data.user_id, data.username]]);
          rtc.handleParticipantJoined(data).catch(() => {});
          break;
        }
        case 'PARTICIPANT_LEFT': {
          if (data.project_id) {
            setActiveCallByProject((prev) => {
              const call = prev[data.project_id];
              if (!call || call.call_id !== data.call_id) return prev;
              return {
                ...prev,
                [data.project_id]: {
                  ...call,
                  participants: (call.participants || []).filter((p) => p.pc_id !== data.pc_id),
                },
              };
            });
          }
          rtc.handleParticipantLeft(data);
          break;
        }
        case 'CALL_ENDED': {
          if (data.project_id) {
            setActiveCallByProject((prev) => ({ ...prev, [data.project_id]: null }));
          }
          rtc.handleCallEnded(data);
          notify(`Call #${data.call_id} ended`, 'info');
          break;
        }
        case 'RTC_DESCRIPTION': {
          rtc.handleRemoteDescription(data, lookupName).catch((err) => {
            notify(`WebRTC SDP error: ${err.message}`, 'error');
          });
          break;
        }
        case 'ICE_CANDIDATE': {
          rtc.handleRemoteIce(data, lookupName).catch(() => {});
          break;
        }
        case 'PROTOCOL_ERROR': {
          notify(`[PROTOCOL_ERROR] ${data.message || data.code}`, 'error');
          break;
        }
        default:
          break;
      }
    });

    return () => {
      unsubState();
      unsubLog();
      unsubEvents();
    };
  }, [client, rtc, loadProjects, loadInvitations, loadProjectBundle, loadProjectMembers, loadProjectTasks, loadActiveCall, loadDmHistory, registerUsers, notify]);

  // Load project data whenever activeProjectId changes.
  useEffect(() => {
    if (user && activeProjectId) {
      setConflictMsg('');
      loadProjectBundle(activeProjectId, false);
    }
  }, [user, activeProjectId, loadProjectBundle]);

  // Clear unread counter when opening Chat or DM.
  useEffect(() => {
    if (activeView === 'chat' && activeProjectId) {
      setUnreadChatByProject((prev) => (prev[activeProjectId] ? { ...prev, [activeProjectId]: 0 } : prev));
    }
  }, [activeView, activeProjectId]);

  useEffect(() => {
    if (activeView === 'dm' && activeDmPeerId) {
      setUnreadDmByPeer((prev) => (prev[activeDmPeerId] ? { ...prev, [activeDmPeerId]: 0 } : prev));
    }
  }, [activeView, activeDmPeerId]);

  // ---- Auth Actions -------------------------------------------------------

  async function handleRegister(username, password) {
    return client.request('REGISTER', { username, password });
  }

  async function handleLogin(username, password) {
    const res = await client.login(username, password);
    const u = { user_id: res.user_id, username: res.username };
    setUser(u);
    registerUsers([[u.user_id, u.username]]);
    await Promise.allSettled([loadProjects(), loadInvitations()]);
  }

  async function handleLogout() {
    rtc.teardown();
    await client.logout();
    setUser(null);
    setProjects([]);
    setActiveProjectId(null);
    setInvitations([]);
    setMembersByProject({});
    setTasksByProject({});
    setSprintsByProject({});
    setActiveSprintByProject({});
    setChatByProject({});
    setCommentsByTask({});
    setFilesByTask({});
    setDmByPeer({});
    setActiveDmPeerId(null);
    setSelectedTaskId(null);
    setActiveCallByProject({});
    setUnreadChatByProject({});
    setUnreadDmByPeer({});
    setConflictMsg('');
  }

  async function handlePing() {
    try {
      const res = await client.request('PING', {});
      notify(`PONG · server_time ${res.server_time}`, 'success');
    } catch (err) {
      notify(`PING failed: ${err.message}`, 'error');
    }
  }

  // ---- Project & Invite Actions -------------------------------------------

  async function handleCreateProject(name) {
    const res = await client.request('CREATE_PROJECT', { name });
    await loadProjects();
    setActiveProjectId(res.project_id);
    setActiveView('board');
    notify(`Created project "${name}" (#${res.project_id})`, 'success');
  }

  async function handleInviteMember(target) {
    const payload = { project_id: activeProjectId };
    if (/^\d+$/.test(target)) payload.user_id = Number(target);
    else payload.username = target;
    return client.request('INVITE_MEMBER', payload);
  }

  async function handleRemoveMember(userId) {
    const pid = activeProjectId;
    const res = await client.request('REMOVE_MEMBER', { project_id: pid, user_id: userId });
    await Promise.allSettled([loadProjectMembers(pid), loadProjectTasks(pid), loadActiveCall(pid)]);
    const extra = res.unassigned_tasks
      ? ` (${res.unassigned_tasks} task${res.unassigned_tasks > 1 ? 's' : ''} unassigned)`
      : '';
    notify(`Removed ${res.username || `user #${userId}`} from project${extra}`, 'success');
    return res;
  }

  async function handleRespondInvite(invitationId, accept) {
    try {
      const res = await client.request('RESPOND_INVITE', {
        invitation_id: invitationId,
        accept,
      });
      await loadInvitations();
      if (accept) {
        await loadProjects();
        setActiveProjectId(res.project_id);
        setActiveView('board');
        notify(`Joined project #${res.project_id}`, 'success');
      } else {
        notify('Invitation declined', 'info');
      }
    } catch (err) {
      notify(`[${err.code || 'ERROR'}] ${err.message}`, 'error');
    }
  }

  // ---- Task, Comment & File Actions ---------------------------------------

  async function handleCreateTask(payload) {
    const res = await client.request('CREATE_TASK', {
      project_id: activeProjectId,
      ...payload,
    });
    await loadProjectTasks(activeProjectId);
    notify(`Created TF-${res.task_id}`, 'success');
  }

  async function handleSelectTask(taskId) {
    setSelectedTaskId(taskId);
    try {
      await loadTaskDetails(taskId);
    } catch (err) {
      notify(`[${err.code || 'ERROR'}] ${err.message}`, 'error');
    }
  }

  async function handleMoveStatus(task, nextStatus) {
    try {
      const res = await client.request('SET_TASK_STATUS', {
        task_id: task.task_id,
        status: nextStatus,
        expected_version: task.version,
      });
      setConflictMsg('');
      setTasksByProject((prev) => ({
        ...prev,
        [task.project_id]: (prev[task.project_id] || []).map((t) =>
          t.task_id === task.task_id ? { ...t, status: res.status, version: res.version } : t,
        ),
      }));
    } catch (err) {
      if (err.code === 'VERSION_CONFLICT') {
        setConflictMsg(`Version conflict on TF-${task.task_id}: ${err.message}`);
      } else {
        notify(`[${err.code || 'ERROR'}] ${err.message}`, 'error');
      }
      throw err;
    }
  }

  async function handleUpdateTask(task, patch) {
    try {
      const res = await client.request('UPDATE_TASK', {
        task_id: task.task_id,
        expected_version: task.version,
        patch,
      });
      setConflictMsg('');
      if (res.task) {
        setTasksByProject((prev) => ({
          ...prev,
          [task.project_id]: mergeById(prev[task.project_id] || [], [res.task], 'task_id'),
        }));
      }
      notify(`Updated TF-${task.task_id} (v${res.task?.version})`, 'success');
    } catch (err) {
      if (err.code === 'VERSION_CONFLICT') {
        setConflictMsg(`Version conflict on TF-${task.task_id}: ${err.message}`);
      }
      throw err;
    }
  }

  async function handleCompleteSprint() {
    try {
      const res = await client.request('COMPLETE_SPRINT', { project_id: activeProjectId });
      if (Array.isArray(res.sprints)) {
        setSprintsByProject((prev) => ({ ...prev, [activeProjectId]: res.sprints }));
      }
      if (res.active_sprint) {
        setActiveSprintByProject((prev) => ({ ...prev, [activeProjectId]: res.active_sprint }));
      }
      await loadProjectTasks(activeProjectId);
      notify(
        `Sprint ${res.completed_sprint} completed! ${res.completed_count} Done stayed archived, ${res.carried_over_count} moved to Sprint ${res.active_sprint}.`,
        'success',
      );
    } catch (err) {
      notify(`[${err.code || 'ERROR'}] ${err.message}`, 'error');
    }
  }

  async function handleAddComment(taskId, text) {
    const res = await client.request('ADD_COMMENT', { task_id: taskId, text });
    const item = {
      comment_id: res.comment_id,
      task_id: taskId,
      author_id: user.user_id,
      author: user.username,
      text,
      created_at: res.created_at,
    };
    setCommentsByTask((prev) => ({
      ...prev,
      [taskId]: mergeById(prev[taskId] || [], [item], 'comment_id'),
    }));
  }

  function handleFileUploaded(taskId, uploaded) {
    const item = {
      ...uploaded,
      uploader_id: user.user_id,
      uploader: user.username,
    };
    setFilesByTask((prev) => ({
      ...prev,
      [taskId]: mergeById(prev[taskId] || [], [item], 'file_id'),
    }));
  }

  // ---- Chat & DM Actions --------------------------------------------------

  async function handleSendChat(text) {
    try {
      const res = await client.request('SEND_CHAT', { project_id: activeProjectId, text });
      const msg = {
        message_id: res.message_id,
        project_id: activeProjectId,
        sender_id: user.user_id,
        sender: user.username,
        text,
        created_at: res.created_at,
      };
      setChatByProject((prev) => ({
        ...prev,
        [activeProjectId]: mergeById(prev[activeProjectId] || [], [msg], 'message_id'),
      }));
    } catch (err) {
      notify(`[${err.code || 'ERROR'}] ${err.message}`, 'error');
    }
  }

  async function handleSelectDmPeer(peerId) {
    setActiveDmPeerId(peerId);
    setUnreadDmByPeer((prev) => ({ ...prev, [peerId]: 0 }));
    try {
      await loadDmHistory(peerId, false);
    } catch (err) {
      notify(`[${err.code || 'ERROR'}] ${err.message}`, 'error');
    }
  }

  async function handleSendDm(peerId, text) {
    try {
      const res = await client.request('SEND_DM', { recipient_id: peerId, text });
      const msg = {
        message_id: res.message_id,
        sender_id: user.user_id,
        sender: user.username,
        recipient_id: peerId,
        recipient: knownUsers[peerId] || `User #${peerId}`,
        text,
        created_at: res.created_at,
      };
      setDmByPeer((prev) => ({
        ...prev,
        [peerId]: mergeById(prev[peerId] || [], [msg], 'message_id'),
      }));
    } catch (err) {
      notify(`[${err.code || 'ERROR'}] ${err.message}`, 'error');
    }
  }

  // ---- WebRTC Call Actions ------------------------------------------------

  async function handleStartCall(preferSynthetic) {
    try {
      const res = await client.request('CREATE_CALL', { project_id: activeProjectId });
      await rtc.enterCall({
        callId: res.call_id,
        projectId: activeProjectId,
        pcId: res.pc_id,
        sfuRoomId: res.sfu_room_id,
        iceServers: res.ice_servers,
        participants: [],
        preferSynthetic,
        username: user.username,
      });
      await loadActiveCall(activeProjectId);
      notify(`Started call #${res.call_id}`, 'success');
    } catch (err) {
      notify(`[${err.code || 'ERROR'}] ${err.message}`, 'error');
    }
  }

  async function handleJoinCall(callId, preferSynthetic) {
    try {
      const res = await client.request('JOIN_CALL', { call_id: callId });
      await rtc.enterCall({
        callId: res.call_id,
        projectId: res.project_id,
        pcId: res.pc_id,
        sfuRoomId: res.sfu_room_id,
        iceServers: res.ice_servers,
        participants: res.participants || [],
        preferSynthetic,
        username: user.username,
      });
      await loadActiveCall(activeProjectId);
      notify(`Joined call #${callId}`, 'success');
    } catch (err) {
      notify(`[${err.code || 'ERROR'}] ${err.message}`, 'error');
    }
  }

  async function handleLeaveCall(callId) {
    try {
      await client.request('LEAVE_CALL', { call_id: callId });
    } catch (err) {
      notify(`[${err.code || 'ERROR'}] ${err.message}`, 'error');
    } finally {
      rtc.teardown();
      if (activeProjectId) loadActiveCall(activeProjectId).catch(() => {});
    }
  }

  async function handleEndCall(callId) {
    try {
      await client.request('END_CALL', { call_id: callId });
      rtc.teardown();
      setActiveCallByProject((prev) => ({ ...prev, [activeProjectId]: null }));
      notify(`Ended call #${callId}`, 'info');
    } catch (err) {
      notify(`[${err.code || 'ERROR'}] ${err.message}`, 'error');
    }
  }

  // ---- Derived State ------------------------------------------------------

  const activeProject = useMemo(
    () => projects.find((p) => p.project_id === activeProjectId) || null,
    [projects, activeProjectId],
  );
  const currentMembers = activeProjectId ? membersByProject[activeProjectId] || [] : [];
  const currentTasks = activeProjectId ? tasksByProject[activeProjectId] || [] : [];
  const currentSprints = activeProjectId ? sprintsByProject[activeProjectId] || [] : [];
  const currentActiveSprint = activeProjectId ? activeSprintByProject[activeProjectId] || 1 : 1;
  const currentChat = activeProjectId ? chatByProject[activeProjectId] || [] : [];
  const currentCall = activeProjectId ? activeCallByProject[activeProjectId] || null : null;
  const selectedTask = useMemo(
    () => currentTasks.find((t) => t.task_id === selectedTaskId) || null,
    [currentTasks, selectedTaskId],
  );

  const knownPeers = useMemo(() => {
    const map = new Map();
    for (const [uidStr, uname] of Object.entries(knownUsers)) {
      const uid = Number(uidStr);
      if (uid && uid !== user?.user_id) map.set(uid, { user_id: uid, username: uname });
    }
    for (const uidStr of Object.keys(dmByPeer)) {
      const uid = Number(uidStr);
      if (uid && uid !== user?.user_id && !map.has(uid)) {
        map.set(uid, { user_id: uid, username: `User #${uid}` });
      }
    }
    return Array.from(map.values()).sort((a, b) => a.user_id - b.user_id);
  }, [knownUsers, dmByPeer, user]);

  const totalUnreadDm = useMemo(
    () => Object.values(unreadDmByPeer).reduce((acc, n) => acc + (n || 0), 0),
    [unreadDmByPeer],
  );

  const currentUnreadChat = activeProjectId ? unreadChatByProject[activeProjectId] || 0 : 0;

  return (
    <div className="app-root">
      {!user ? (
        <>
          <AuthScreen
            connState={connState}
            onLogin={handleLogin}
            onRegister={handleRegister}
            onPing={handlePing}
            logOpen={logOpen}
            onToggleLog={() => setLogOpen((v) => !v)}
            logCount={logs.length}
          />
          {logOpen && (
            <ProtocolLogDrawer logs={logs} onClear={() => client.clearLogs()} onClose={() => setLogOpen(false)} />
          )}
        </>
      ) : (
        <>
          <Topbar
            user={user}
            activeProject={activeProject}
            connState={connState}
            invitations={invitations}
            activeCall={currentCall}
            logOpen={logOpen}
            logCount={logs.length}
            onPing={handlePing}
            onRespondInvite={handleRespondInvite}
            onJumpToCall={() => setActiveView('call')}
            onToggleLog={() => setLogOpen((v) => !v)}
            onLogout={handleLogout}
          />

          <div className="workspace-body">
            <Sidebar
              projects={projects}
              activeProjectId={activeProjectId}
              activeView={activeView}
              unreadChat={currentUnreadChat}
              unreadDm={totalUnreadDm}
              hasActiveCall={Boolean(currentCall)}
              wsUrl={client.wsUrl}
              onSelectProject={(pid) => {
                setActiveProjectId(pid);
                setSelectedTaskId(null);
                if (activeView === 'dm') setActiveView('board');
              }}
              onSelectView={(v) => setActiveView(v)}
              onOpenCreateProject={() => setShowCreateProject(true)}
            />

            <main className="main-area">
              {activeView === 'dm' ? (
                <DmView
                  currentUser={user}
                  knownPeers={knownPeers}
                  activePeerId={activeDmPeerId}
                  messages={activeDmPeerId ? dmByPeer[activeDmPeerId] || [] : []}
                  unreadByPeer={unreadDmByPeer}
                  onSelectPeer={handleSelectDmPeer}
                  onSendDm={handleSendDm}
                  onRefreshDm={(peerId) => loadDmHistory(peerId, false)}
                />
              ) : !activeProject ? (
                <div className="empty-state" style={{ margin: 'auto' }}>
                  <FolderPlus size={40} color="var(--blue)" />
                  <h3>Welcome to TeamFlow, {user.username}</h3>
                  <p>
                    Create your first project to unlock Jira-style Kanban boards, Gantt timelines, group chat,
                    file attachments, and WebRTC calls — or check the bell icon for pending invitations.
                  </p>
                  <button type="button" className="btn btn-primary" onClick={() => setShowCreateProject(true)}>
                    Create project
                  </button>
                </div>
              ) : activeView === 'board' ? (
                <BoardView
                  project={activeProject}
                  tasks={currentTasks}
                  sprints={currentSprints}
                  activeSprintNum={currentActiveSprint}
                  members={currentMembers}
                  selectedTaskId={selectedTaskId}
                  conflictMsg={conflictMsg}
                  onClearConflict={() => setConflictMsg('')}
                  onRefresh={() => loadProjectTasks(activeProject.project_id)}
                  onOpenCreateTask={() => setShowCreateTask(true)}
                  onSelectTask={handleSelectTask}
                  onMoveStatus={(task, status) => handleMoveStatus(task, status).catch(() => {})}
                  onCompleteSprint={handleCompleteSprint}
                />
              ) : activeView === 'gantt' ? (
                <GanttView
                  project={activeProject}
                  tasks={currentTasks}
                  onRefresh={() => loadProjectTasks(activeProject.project_id)}
                  onOpenCreateTask={() => setShowCreateTask(true)}
                  onSelectTask={handleSelectTask}
                />
              ) : activeView === 'chat' ? (
                <ChatView
                  project={activeProject}
                  currentUser={user}
                  members={currentMembers}
                  messages={currentChat}
                  onSend={handleSendChat}
                  onRefresh={() => loadProjectChat(activeProject.project_id, false)}
                />
              ) : activeView === 'call' ? (
                <CallView
                  project={activeProject}
                  user={user}
                  activeCall={currentCall}
                  rtcState={rtcState}
                  onRefreshCall={() => loadActiveCall(activeProject.project_id)}
                  onStartCall={handleStartCall}
                  onJoinCall={handleJoinCall}
                  onLeaveCall={handleLeaveCall}
                  onEndCall={handleEndCall}
                  onToggleMic={() => rtc.toggleMic()}
                  onToggleCam={() => rtc.toggleCam()}
                />
              ) : (
                <MembersView
                  project={activeProject}
                  currentUser={user}
                  members={currentMembers}
                  onInvite={handleInviteMember}
                  onRemoveMember={handleRemoveMember}
                  onRefresh={() => loadProjectMembers(activeProject.project_id)}
                  onOpenDm={(peerId) => {
                    setActiveView('dm');
                    handleSelectDmPeer(peerId);
                  }}
                />
              )}
            </main>
          </div>

          {logOpen && (
            <ProtocolLogDrawer logs={logs} onClear={() => client.clearLogs()} onClose={() => setLogOpen(false)} />
          )}

          {selectedTask && (
            <TaskDrawer
              client={client}
              task={selectedTask}
              members={currentMembers}
              comments={commentsByTask[selectedTask.task_id] || []}
              files={filesByTask[selectedTask.task_id] || []}
              onClose={() => setSelectedTaskId(null)}
              onUpdateTask={handleUpdateTask}
              onSetStatus={handleMoveStatus}
              onAddComment={handleAddComment}
              onFileUploaded={handleFileUploaded}
              onNotify={notify}
            />
          )}

          {showCreateProject && (
            <CreateProjectModal onClose={() => setShowCreateProject(false)} onCreate={handleCreateProject} />
          )}

          {showCreateTask && activeProject && (
            <CreateTaskModal
              projectName={activeProject.name}
              activeSprintNum={currentActiveSprint}
              members={currentMembers}
              onClose={() => setShowCreateTask(false)}
              onCreate={handleCreateTask}
            />
          )}
        </>
      )}

      {toasts.length > 0 && (
        <div className="toast-stack">
          {toasts.map((t) => (
            <div key={t.id} className={`toast ${t.tone}`}>
              <span>{t.message}</span>
            </div>
          ))}
        </div>
      )}
    </div>
  );
}
