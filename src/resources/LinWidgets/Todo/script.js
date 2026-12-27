(function () {
  'use strict';

  const DEFAULT_WIDGET_ID = 'lindesk.todo';
  const LEGACY_TASKS_KEY = 'lindesk_todo_tasks';
  const LEGACY_TITLE_KEY = 'lindesk_todo_title';
  const LEGACY_ACCENT_KEY = 'lindesk_todo_accent';
  const LEGACY_AUTO_ARCHIVE_KEY = 'lindesk_todo_auto_archive';
  const STATE_KEY = 'lindesk_todo_state_v2';

  function getWidgetId() {
    if (window.LinDesk && window.LinDesk.instanceId) return window.LinDesk.instanceId;
    if (window.desktop && window.desktop.widgetId) return window.desktop.widgetId;
    if (window.desktop && window.desktop.instanceId) return window.desktop.instanceId;
    return DEFAULT_WIDGET_ID;
  }

  function getBaseWidgetId() {
    const id = getWidgetId();
    // 兼容多实例后缀，如 lindesk.todo#2 -> lindesk.todo
    return String(id).split('#')[0] || DEFAULT_WIDGET_ID;
  }

  const activeList = document.getElementById('activeList');
  const completedList = document.getElementById('completedList');
  const completedSection = document.getElementById('completedSection');
  const completedHeader = document.getElementById('completedHeader');
  const completedTitle = document.getElementById('completedTitle');
  const archiveCompletedBtn = document.getElementById('archiveCompletedBtn');
  const todoInput = document.getElementById('todoInput');
  const settingsBtn = document.getElementById('settingsBtn');
  const progressBadge = document.getElementById('progressBadge');
  const emptyState = document.getElementById('emptyState');

  let state = {
    tasks: [],
    title: '今日待办',
    accent: '#0284c7',
    autoArchive: true,
    updatedAt: 0
  };

  let isCompletedExpanded = false;
  let draggingTaskId = null;
  let syncChannel = null;

  try {
    if (typeof BroadcastChannel !== 'undefined') {
      syncChannel = new BroadcastChannel('lindesk_todo_sync');
    }
  } catch (_) { }

  function getStartOfToday() {
    const now = new Date();
    return new Date(now.getFullYear(), now.getMonth(), now.getDate()).getTime();
  }

  function normalizeTasks(list) {
    if (!Array.isArray(list)) return [];
    return list.map((item, idx) => ({
      id: item.id || ('task_' + Date.now() + '_' + idx + '_' + Math.random().toString(36).slice(2, 6)),
      text: typeof item.text === 'string' ? item.text : '',
      pinned: Boolean(item.pinned),
      completed: Boolean(item.completed),
      archived: Boolean(item.archived),
      order: typeof item.order === 'number' ? item.order : idx * 10,
      createdAt: typeof item.createdAt === 'number' ? item.createdAt : Date.now(),
      completedAt: typeof item.completedAt === 'number' ? item.completedAt : null,
      archivedAt: typeof item.archivedAt === 'number' ? item.archivedAt : null
    })).filter(item => item.text.trim().length > 0);
  }

  function readLocalState() {
    // 1. 优先读取新版聚合状态
    try {
      const raw = localStorage.getItem(STATE_KEY);
      if (raw) {
        const parsed = JSON.parse(raw);
        if (parsed && typeof parsed === 'object') {
          return {
            tasks: normalizeTasks(parsed.tasks),
            title: typeof parsed.title === 'string' && parsed.title.trim() ? parsed.title : '今日待办',
            accent: typeof parsed.accent === 'string' && parsed.accent ? parsed.accent : '#0284c7',
            autoArchive: parsed.autoArchive !== false,
            updatedAt: typeof parsed.updatedAt === 'number' ? parsed.updatedAt : 0
          };
        }
      }
    } catch (_) { }

    // 2. 兼容迁移旧版分散存储键（含带 instanceId 后缀的历史键）
    const wid = getWidgetId();
    const candidateTaskKeys = [
      `${LEGACY_TASKS_KEY}_inst_${wid}`,
      `${LEGACY_TASKS_KEY}_inst_${DEFAULT_WIDGET_ID}`,
      LEGACY_TASKS_KEY
    ];
    let migratedTasks = [];
    for (const k of candidateTaskKeys) {
      try {
        const raw = localStorage.getItem(k);
        if (raw) {
          const parsed = normalizeTasks(JSON.parse(raw));
          if (parsed.length > 0) {
            migratedTasks = parsed;
            break;
          }
        }
      } catch (_) { }
    }

    const title = localStorage.getItem(`${LEGACY_TITLE_KEY}_inst_${wid}`)
      || localStorage.getItem(LEGACY_TITLE_KEY)
      || '今日待办';
    const accent = localStorage.getItem(`${LEGACY_ACCENT_KEY}_inst_${wid}`)
      || localStorage.getItem(LEGACY_ACCENT_KEY)
      || '#0284c7';
    const autoArchiveRaw = localStorage.getItem(`${LEGACY_AUTO_ARCHIVE_KEY}_inst_${wid}`)
      ?? localStorage.getItem(LEGACY_AUTO_ARCHIVE_KEY);

    return {
      tasks: migratedTasks,
      title: title,
      accent: accent,
      autoArchive: autoArchiveRaw !== 'false',
      updatedAt: migratedTasks.length > 0 ? Date.now() : 0
    };
  }

  function writeLocalState() {
    try {
      localStorage.setItem(STATE_KEY, JSON.stringify(state));
      localStorage.setItem(LEGACY_TASKS_KEY, JSON.stringify(state.tasks));
      localStorage.setItem(LEGACY_TITLE_KEY, state.title);
      localStorage.setItem(LEGACY_ACCENT_KEY, state.accent);
      localStorage.setItem(LEGACY_AUTO_ARCHIVE_KEY, state.autoArchive ? 'true' : 'false');
    } catch (_) { }
  }

  function pushStateToHost() {
    const payloadSettings = {
      tasks: state.tasks,
      title: state.title,
      accent: state.accent,
      autoArchive: state.autoArchive,
      updatedAt: state.updatedAt
    };

    // 通过 C++ 底座 save_widget_settings 持久化到 widget.json，供 Hub 设置页无缝读取
    try {
      if (window.chrome && window.chrome.webview && typeof window.chrome.webview.postMessage === 'function') {
        window.chrome.webview.postMessage({
          type: 'widget_manager_request',
          action: 'save_widget_settings',
          widgetId: getBaseWidgetId(),
          instanceId: getWidgetId(),
          settings: payloadSettings
        });
      }
    } catch (_) { }

    // 同源 BroadcastChannel 实时广播
    try {
      if (syncChannel) {
        syncChannel.postMessage({
          type: 'todo_state_updated',
          settings: payloadSettings
        });
      }
    } catch (_) { }
  }

  function persistState(shouldPushHost) {
    state.updatedAt = Date.now();
    writeLocalState();
    if (shouldPushHost !== false) {
      pushStateToHost();
    }
  }

  function applyIncomingSettings(incoming, fromHost) {
    if (!incoming || typeof incoming !== 'object') return false;
    const hasTodoData = Array.isArray(incoming.tasks)
      || typeof incoming.title === 'string'
      || typeof incoming.accent === 'string'
      || typeof incoming.autoArchive === 'boolean';
    if (!hasTodoData) return false;

    const incomingTs = typeof incoming.updatedAt === 'number' ? incoming.updatedAt : 0;
    // 如果远端有更晚的更新时间，或者本地尚无记录，则合并应用
    if (incomingTs > 0 && incomingTs < state.updatedAt) {
      return false;
    }

    if (Array.isArray(incoming.tasks)) {
      state.tasks = normalizeTasks(incoming.tasks);
    }
    if (typeof incoming.title === 'string' && incoming.title.trim()) {
      state.title = incoming.title.trim();
    }
    if (typeof incoming.accent === 'string' && incoming.accent) {
      state.accent = incoming.accent;
    }
    if (typeof incoming.autoArchive === 'boolean') {
      state.autoArchive = incoming.autoArchive;
    }
    if (incomingTs > state.updatedAt) {
      state.updatedAt = incomingTs;
    }

    writeLocalState();
    applyAppearance();
    renderTasks();

    if (!fromHost) {
      pushStateToHost();
    }
    return true;
  }

  function pullFromHostStorage() {
    if (!window.desktop || !window.desktop.storage || typeof window.desktop.storage.all !== 'function') {
      return;
    }
    window.desktop.storage.all('widget').then((res) => {
      if (!res || typeof res !== 'object') {
        if (state.tasks.length > 0) pushStateToHost();
        return;
      }
      const hostHasTasks = Array.isArray(res.tasks);
      const hostTs = typeof res.updatedAt === 'number' ? res.updatedAt : 0;

      if (hostHasTasks && (hostTs >= state.updatedAt || state.tasks.length === 0)) {
        applyIncomingSettings(res, true);
        if (runAutoArchiveIfNeeded()) {
          renderTasks();
        }
      } else if (state.tasks.length > 0) {
        // 底座尚无数据或较旧，将桌面已有待办立即同步落盘，保证打开设置页即刻可见
        pushStateToHost();
      }
    }).catch(() => { });
  }

  function runAutoArchiveIfNeeded() {
    if (!state.autoArchive) return false;
    const todayStart = getStartOfToday();
    let changed = false;
    state.tasks.forEach(task => {
      // 仅对昨天及更早之前已完成的任务自动归档；未完成任务无论哪天创建永远保留在桌面显示
      if (task.completed && !task.archived) {
        const doneTime = task.completedAt || task.createdAt;
        if (doneTime < todayStart) {
          task.archived = true;
          task.archivedAt = Date.now();
          changed = true;
        }
      }
    });
    if (changed) {
      persistState(true);
    }
    return changed;
  }

  function getSortedActiveTasks() {
    return state.tasks
      .filter(t => !t.completed && !t.archived)
      .sort((a, b) => {
        if (a.pinned !== b.pinned) return a.pinned ? -1 : 1;
        if (a.order !== b.order) return a.order - b.order;
        return b.createdAt - a.createdAt;
      });
  }

  function getVisibleCompletedTasks() {
    return state.tasks
      .filter(t => t.completed && !t.archived)
      .sort((a, b) => (b.completedAt || b.createdAt) - (a.completedAt || a.createdAt));
  }

  function clearDragClasses() {
    activeList.querySelectorAll('.todo-item').forEach(el => {
      el.classList.remove('dragging', 'drag-over-top', 'drag-over-bottom');
    });
  }

  function reorderActiveTask(dragId, targetId, insertAfter) {
    if (!dragId || !targetId || dragId === targetId) return;
    const activeOrdered = getSortedActiveTasks();
    const dragIdx = activeOrdered.findIndex(t => t.id === dragId);
    const targetIdx = activeOrdered.findIndex(t => t.id === targetId);
    if (dragIdx === -1 || targetIdx === -1) return;

    const dragged = activeOrdered[dragIdx];
    const target = activeOrdered[targetIdx];

    dragged.pinned = target.pinned;

    activeOrdered.splice(dragIdx, 1);
    let newTargetIdx = activeOrdered.findIndex(t => t.id === targetId);
    if (insertAfter) newTargetIdx += 1;
    activeOrdered.splice(newTargetIdx, 0, dragged);

    activeOrdered.forEach((item, idx) => {
      item.order = idx * 10;
    });

    persistState(true);
    renderTasks();
  }

  function createTaskElement(task, isDraggable) {
    const li = document.createElement('li');
    li.className = `todo-item ${task.pinned && !task.completed ? 'pinned' : ''} ${task.completed ? 'completed' : ''}`;
    li.dataset.id = task.id;

    if (isDraggable) {
      li.draggable = true;

      li.addEventListener('dragstart', (e) => {
        if (e.target.closest('input') || e.target.closest('button')) {
          e.preventDefault();
          return;
        }
        draggingTaskId = task.id;
        li.classList.add('dragging');
        if (e.dataTransfer) {
          e.dataTransfer.effectAllowed = 'move';
          e.dataTransfer.setData('text/plain', task.id);
        }
      });

      li.addEventListener('dragover', (e) => {
        if (!draggingTaskId || draggingTaskId === task.id) return;
        e.preventDefault();
        const rect = li.getBoundingClientRect();
        const isAfter = (e.clientY - rect.top) > rect.height / 2;
        li.classList.toggle('drag-over-top', !isAfter);
        li.classList.toggle('drag-over-bottom', isAfter);
      });

      li.addEventListener('dragleave', () => {
        li.classList.remove('drag-over-top', 'drag-over-bottom');
      });

      li.addEventListener('drop', (e) => {
        e.preventDefault();
        const rect = li.getBoundingClientRect();
        const isAfter = (e.clientY - rect.top) > rect.height / 2;
        const sourceId = draggingTaskId;
        draggingTaskId = null;
        clearDragClasses();
        reorderActiveTask(sourceId, task.id, isAfter);
      });

      li.addEventListener('dragend', () => {
        draggingTaskId = null;
        clearDragClasses();
      });
    }

    const checkbox = document.createElement('div');
    checkbox.className = 'custom-checkbox';
    checkbox.innerHTML = `<svg width="11" height="11" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="3" stroke-linecap="round" stroke-linejoin="round"><polyline points="20 6 9 17 4 12"></polyline></svg>`;
    checkbox.addEventListener('click', (e) => {
      e.stopPropagation();
      toggleTask(task.id);
    });

    const span = document.createElement('span');
    span.className = 'todo-text';
    span.textContent = task.text;
    span.title = '双击可修改内容';
    span.addEventListener('dblclick', (e) => {
      e.stopPropagation();
      startInlineEdit(span, task.id);
    });

    const actions = document.createElement('div');
    actions.className = 'item-actions';

    if (!task.completed) {
      const pinBtn = document.createElement('button');
      pinBtn.type = 'button';
      pinBtn.className = `item-action-btn pin-btn ${task.pinned ? 'active' : ''}`;
      pinBtn.title = task.pinned ? '取消置顶' : '置顶此项';
      pinBtn.innerHTML = `<svg width="12" height="12" viewBox="0 0 24 24" fill="${task.pinned ? 'currentColor' : 'none'}" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M12 17v5"></path><path d="M9 10.76a2 2 0 0 1-1.11 1.79l-1.78.9A2 2 0 0 0 5 15.24V16a1 1 0 0 0 1 1h12a1 1 0 0 0 1-1v-.76a2 2 0 0 0-1.11-1.79l-1.78-.9A2 2 0 0 1 15 10.76V7a1 1 0 0 1 1-1 2 2 0 0 0 0-4H8a2 2 0 0 0 0 4 1 1 0 0 1 1 1z"></path></svg>`;
      pinBtn.addEventListener('click', (e) => {
        e.stopPropagation();
        togglePin(task.id);
      });
      actions.appendChild(pinBtn);
    }

    const delBtn = document.createElement('button');
    delBtn.type = 'button';
    delBtn.className = 'item-action-btn del-btn';
    delBtn.title = '删除';
    delBtn.innerHTML = `<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><line x1="18" y1="6" x2="6" y2="18"></line><line x1="6" y1="6" x2="18" y2="18"></line></svg>`;
    delBtn.addEventListener('click', (e) => {
      e.stopPropagation();
      deleteTask(task.id);
    });
    actions.appendChild(delBtn);

    li.appendChild(checkbox);
    li.appendChild(span);
    li.appendChild(actions);
    return li;
  }

  function renderTasks() {
    activeList.innerHTML = '';
    completedList.innerHTML = '';

    const activeTasks = getSortedActiveTasks();
    const completedTasks = getVisibleCompletedTasks();

    progressBadge.textContent = `${activeTasks.length} 待办`;

    if (activeTasks.length === 0) {
      emptyState.classList.remove('hidden');
      if (completedTasks.length > 0) {
        emptyState.querySelector('.empty-text').textContent = '当前待办已全部完成';
        emptyState.querySelector('.empty-sub').textContent = '可展开下方已完成项或归档至历史记录';
      } else {
        emptyState.querySelector('.empty-text').textContent = '暂无待办事项';
        emptyState.querySelector('.empty-sub').textContent = '在上方输入新任务，回车立即保存';
      }
    } else {
      emptyState.classList.add('hidden');
      activeTasks.forEach(task => {
        activeList.appendChild(createTaskElement(task, true));
      });
    }

    if (completedTasks.length === 0) {
      completedSection.classList.add('hidden');
      isCompletedExpanded = false;
      completedSection.classList.remove('expanded');
      completedList.classList.add('hidden');
    } else {
      completedSection.classList.remove('hidden');
      completedTitle.textContent = `已完成 ${completedTasks.length}`;
      completedTasks.forEach(task => {
        completedList.appendChild(createTaskElement(task, false));
      });
      if (isCompletedExpanded) {
        completedSection.classList.add('expanded');
        completedList.classList.remove('hidden');
      } else {
        completedSection.classList.remove('expanded');
        completedList.classList.add('hidden');
      }
    }
  }

  function startInlineEdit(spanElement, taskId) {
    const idx = state.tasks.findIndex(t => t.id === taskId);
    if (idx === -1) return;

    const li = spanElement.closest('.todo-item');
    if (li) li.draggable = false;

    const originalText = state.tasks[idx].text;
    const input = document.createElement('input');
    input.type = 'text';
    input.className = 'inline-edit-input';
    input.value = originalText;

    let finished = false;
    const finishEdit = (save) => {
      if (finished) return;
      finished = true;
      if (save) {
        const val = input.value.trim();
        state.tasks[idx].text = val || originalText;
        persistState(true);
      }
      renderTasks();
    };

    input.addEventListener('blur', () => finishEdit(true));
    input.addEventListener('keydown', (e) => {
      if (e.key === 'Enter') {
        e.preventDefault();
        finishEdit(true);
      } else if (e.key === 'Escape') {
        e.preventDefault();
        finishEdit(false);
      }
    });

    spanElement.replaceWith(input);
    input.focus();
    input.select();
  }

  function addTask(rawText) {
    let text = rawText.trim();
    if (!text) return;

    let pinned = false;
    if (text.startsWith('!') || text.startsWith('！')) {
      pinned = true;
      text = text.replace(/^[!！]+\s*/, '').trim();
    }
    if (!text) return;

    const activeTasks = getSortedActiveTasks();
    const minOrder = activeTasks.length > 0
      ? Math.min(...activeTasks.map(t => t.order)) - 10
      : 0;

    state.tasks.unshift({
      id: 'task_' + Date.now() + '_' + Math.random().toString(36).slice(2, 7),
      text: text,
      pinned: pinned,
      completed: false,
      archived: false,
      order: minOrder,
      createdAt: Date.now(),
      completedAt: null,
      archivedAt: null
    });

    persistState(true);
    renderTasks();
    todoInput.value = '';
    const main = document.querySelector('.todo-main');
    if (main) main.scrollTop = 0;
  }

  function toggleTask(taskId) {
    const target = state.tasks.find(t => t.id === taskId);
    if (!target) return;
    target.completed = !target.completed;
    target.completedAt = target.completed ? Date.now() : null;
    if (!target.completed) {
      target.archived = false;
      target.archivedAt = null;
    }
    persistState(true);
    renderTasks();
  }

  function togglePin(taskId) {
    const target = state.tasks.find(t => t.id === taskId);
    if (!target) return;
    target.pinned = !target.pinned;
    if (target.pinned) {
      const activeTasks = getSortedActiveTasks();
      const minOrder = activeTasks.length > 0
        ? Math.min(...activeTasks.map(t => t.order)) - 10
        : 0;
      target.order = minOrder;
    }
    persistState(true);
    renderTasks();
  }

  function deleteTask(taskId) {
    state.tasks = state.tasks.filter(t => t.id !== taskId);
    persistState(true);
    renderTasks();
  }

  function archiveCompleted() {
    let changed = false;
    const now = Date.now();
    state.tasks.forEach(task => {
      if (task.completed && !task.archived) {
        task.archived = true;
        task.archivedAt = now;
        changed = true;
      }
    });
    if (changed) {
      persistState(true);
      renderTasks();
    }
  }

  if (todoInput) {
    todoInput.addEventListener('keydown', (e) => {
      if (e.key === 'Enter') {
        e.preventDefault();
        addTask(todoInput.value);
      } else if (e.key === 'Escape') {
        todoInput.blur();
      }
    });
  }

  if (completedHeader) {
    completedHeader.addEventListener('click', (e) => {
      if (e.target.closest('#archiveCompletedBtn')) return;
      isCompletedExpanded = !isCompletedExpanded;
      renderTasks();
    });
  }

  if (archiveCompletedBtn) {
    archiveCompletedBtn.addEventListener('click', (e) => {
      e.stopPropagation();
      archiveCompleted();
    });
  }

  if (settingsBtn) {
    settingsBtn.addEventListener('click', () => {
      // 打开设置页前确保最新状态已同步落盘
      pushStateToHost();
      if (window.desktop && typeof desktop.openSettings === 'function') {
        desktop.openSettings();
      }
    });
  }

  function hexToRgba(hex, alpha) {
    const clean = String(hex || '').replace('#', '');
    if (clean.length !== 6) return `rgba(2, 132, 199, ${alpha})`;
    const r = parseInt(clean.slice(0, 2), 16);
    const g = parseInt(clean.slice(2, 4), 16);
    const b = parseInt(clean.slice(4, 6), 16);
    return `rgba(${r}, ${g}, ${b}, ${alpha})`;
  }

  function applyAppearance() {
    const el = document.querySelector('.widget-title');
    if (el) el.textContent = state.title || '今日待办';

    const accent = state.accent || '#0284c7';
    document.documentElement.style.setProperty('--accent', accent);
    document.documentElement.style.setProperty('--accent-light', hexToRgba(accent, 0.1));
    document.documentElement.style.setProperty('--accent-ring', hexToRgba(accent, 0.18));
  }

  function handleHostMessage(data) {
    if (!data || typeof data !== 'object') return;
    if (
      data.type === 'settings_updated' ||
      data.type === 'settings_changed' ||
      data.type === 'linwidget_settings_changed_notification' ||
      data.type === '__lindesk_settings_save_success__'
    ) {
      const incoming = data.settings || (data.widget && data.widget.settingsValues);
      if (incoming && typeof incoming === 'object') {
        applyIncomingSettings(incoming, true);
      }
    }
  }

  if (window.chrome && window.chrome.webview && typeof window.chrome.webview.addEventListener === 'function') {
    window.chrome.webview.addEventListener('message', (event) => {
      handleHostMessage(event && event.data);
    });
  }

  window.addEventListener('message', (event) => {
    handleHostMessage(event && event.data);
  });

  if (syncChannel) {
    syncChannel.onmessage = (event) => {
      const data = event && event.data;
      if (data && data.type === 'todo_state_updated' && data.settings) {
        applyIncomingSettings(data.settings, true);
      }
    };
  }

  window.addEventListener('storage', (e) => {
    if (e.key === STATE_KEY || e.key === LEGACY_TASKS_KEY || e.key === LEGACY_TITLE_KEY || e.key === LEGACY_ACCENT_KEY) {
      const local = readLocalState();
      if (local.updatedAt >= state.updatedAt) {
        state = local;
        applyAppearance();
        renderTasks();
      }
    }
  });

  window.addEventListener('focus', () => {
    pullFromHostStorage();
  });

  document.addEventListener('visibilitychange', () => {
    if (!document.hidden) {
      pullFromHostStorage();
    }
  });

  setInterval(() => {
    if (runAutoArchiveIfNeeded()) {
      renderTasks();
    }
  }, 5 * 60 * 1000);

  // 初始化
  state = readLocalState();
  runAutoArchiveIfNeeded();
  applyAppearance();
  renderTasks();
  pullFromHostStorage();
})();
