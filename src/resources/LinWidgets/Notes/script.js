const STORAGE_KEYS = {
  notes: 'notes_pages_v2',
  activeId: 'notes_active_id_v2',
  history: 'notes_history_v2',
  settings: 'notes_settings_v2',
  clearHistoryNonce: 'notes_clear_history_nonce_v2'
};

const VALID_THEMES = ['yellow', 'green', 'blue', 'pink', 'white', 'dark'];
const THEME_DOT_COLORS = {
  yellow: '#f6c945',
  green: '#48bb78',
  blue: '#4299e1',
  pink: '#f56565',
  white: '#cbd5e0',
  dark: '#4a5568'
};

const DEFAULT_SETTINGS = {
  defaultTheme: 'yellow',
  defaultFontSize: 15,
  opacity: 100,
  zoomKey: 'all',
  plainTextPaste: true,
  historyEnabled: true,
  historyRetentionDays: 30,
  historyMaxEntries: 50,
  historySnapshotIntervalMin: 5,
  clearHistoryNonce: 0
};

const noteArea = document.getElementById('noteArea');
const addPageBtn = document.getElementById('addPageBtn');
const pageListBtn = document.getElementById('pageListBtn');
const pageIndicator = document.getElementById('pageIndicator');
const themeDotBtn = document.getElementById('themeDotBtn');
const themePopover = document.getElementById('themePopover');
const historyBtn = document.getElementById('historyBtn');
const settingsBtn = document.getElementById('settingsBtn');

const pageDrawer = document.getElementById('pageDrawer');
const drawerAddBtn = document.getElementById('drawerAddBtn');
const closePageDrawerBtn = document.getElementById('closePageDrawerBtn');
const pageListContainer = document.getElementById('pageListContainer');

const historyDrawer = document.getElementById('historyDrawer');
const closeHistoryDrawerBtn = document.getElementById('closeHistoryDrawerBtn');
const historyListContainer = document.getElementById('historyListContainer');
const historyRetentionTag = document.getElementById('historyRetentionTag');

const confirmDialog = document.getElementById('confirmDialog');
const confirmMessage = document.getElementById('confirmMessage');
const confirmCancel = document.getElementById('confirmCancel');
const confirmYes = document.getElementById('confirmYes');

let state = {
  notes: [],
  activeNoteId: '',
  history: [],
  settings: { ...DEFAULT_SETTINGS },
  lastAppliedClearNonce: 0
};

let saveDebounceTimer = 0;
let pendingDeleteNoteId = '';
let activeContextMenu = null;
const lastAutoSnapshotTimeByNote = new Map();
const lastAutoSnapshotContentByNote = new Map();

function generateId(prefix) {
  return `${prefix}_${Date.now()}_${Math.random().toString(36).slice(2, 7)}`;
}

function whenDesktopReady() {
  if (window.desktop && window.desktop.storage) {
    return Promise.resolve(window.desktop);
  }
  return new Promise((resolve) => {
    const done = () => resolve(window.desktop || window.LinDesk || null);
    window.addEventListener('linwidget:bridge_ready', done, { once: true });
    window.addEventListener('linwidgetready', done, { once: true });
    setTimeout(done, 1200);
  });
}

async function hostStorageGet(key) {
  if (window.desktop && window.desktop.storage && typeof window.desktop.storage.get === 'function') {
    try {
      const value = await window.desktop.storage.get(key, 'widget');
      if (value !== undefined && value !== null) {
        return value;
      }
    } catch (_) {}
  }
  try {
    const raw = localStorage.getItem(key);
    if (raw !== null) {
      return JSON.parse(raw);
    }
  } catch (_) {}
  return null;
}

async function hostStorageAll() {
  if (window.desktop && window.desktop.storage && typeof window.desktop.storage.all === 'function') {
    try {
      const all = await window.desktop.storage.all('widget');
      if (all && typeof all === 'object') {
        return all;
      }
    } catch (_) {}
  }
  return null;
}

async function hostStorageSet(key, value) {
  try {
    localStorage.setItem(key, JSON.stringify(value));
  } catch (_) {}
  if (window.desktop && window.desktop.storage && typeof window.desktop.storage.set === 'function') {
    try {
      await window.desktop.storage.set(key, value, 'widget');
    } catch (_) {}
  }
}

function normalizeSettings(raw) {
  const src = raw && typeof raw === 'object' ? raw : {};
  const merged = { ...DEFAULT_SETTINGS, ...src };
  if (!VALID_THEMES.includes(merged.defaultTheme)) {
    merged.defaultTheme = 'yellow';
  }
  merged.defaultFontSize = Math.max(12, Math.min(28, Number(merged.defaultFontSize) || 15));
  merged.opacity = Math.max(30, Math.min(100, Number(merged.opacity) || 100));
  if (!['all', 'ctrl', 'alt', 'shift', 'none'].includes(merged.zoomKey)) {
    merged.zoomKey = 'all';
  }
  merged.plainTextPaste = merged.plainTextPaste !== false;
  merged.historyEnabled = merged.historyEnabled !== false;
  const retention = Number(merged.historyRetentionDays);
  merged.historyRetentionDays = Number.isFinite(retention) && retention >= 0 ? retention : 30;
  merged.historyMaxEntries = Math.max(10, Math.min(500, Number(merged.historyMaxEntries) || 50));
  merged.historySnapshotIntervalMin = Math.max(1, Math.min(120, Number(merged.historySnapshotIntervalMin) || 5));
  merged.clearHistoryNonce = Number(merged.clearHistoryNonce) || 0;
  return merged;
}

function sanitizeNoteHtml(html) {
  if (!html || typeof html !== 'string') return '';
  if (html === '<br>' || html === '<div><br></div>') return '';
  return html;
}

function extractNoteSummary(html) {
  const temp = document.createElement('div');
  temp.innerHTML = html || '';
  const hasImage = Boolean(temp.querySelector('img'));
  const text = (temp.textContent || '').replace(/\s+/g, ' ').trim();
  if (text) {
    return text.length > 36 ? `${text.slice(0, 36)}…` : text;
  }
  return hasImage ? '[图片便签]' : '空白便签';
}

function formatTime(ts) {
  if (!ts) return '';
  const d = new Date(ts);
  const now = new Date();
  const pad = (n) => String(n).padStart(2, '0');
  const timeStr = `${pad(d.getHours())}:${pad(d.getMinutes())}`;
  if (d.toDateString() === now.toDateString()) {
    return `今天 ${timeStr}`;
  }
  return `${pad(d.getMonth() + 1)}-${pad(d.getDate())} ${timeStr}`;
}

function formatRetentionLabel(days) {
  if (!state.settings.historyEnabled) return '已关闭';
  if (days === 0) return '永久保留';
  return `保留 ${days} 天`;
}

function createEmptyNote(theme, fontSize) {
  const now = Date.now();
  return {
    id: generateId('note'),
    content: '',
    theme: VALID_THEMES.includes(theme) ? theme : state.settings.defaultTheme,
    fontSize: Number(fontSize) || state.settings.defaultFontSize,
    createdAt: now,
    updatedAt: now
  };
}

function getActiveNote() {
  let note = state.notes.find((n) => n.id === state.activeNoteId);
  if (!note && state.notes.length > 0) {
    note = state.notes[0];
    state.activeNoteId = note.id;
  }
  return note || null;
}

function pruneHistory() {
  const now = Date.now();
  const retentionDays = state.settings.historyRetentionDays;
  const maxEntries = state.settings.historyMaxEntries;

  let list = Array.isArray(state.history) ? state.history.slice() : [];
  if (retentionDays > 0) {
    const cutoff = now - retentionDays * 24 * 60 * 60 * 1000;
    list = list.filter((item) => item && Number(item.savedAt) >= cutoff);
  }
  list.sort((a, b) => (Number(b.savedAt) || 0) - (Number(a.savedAt) || 0));
  if (list.length > maxEntries) {
    list = list.slice(0, maxEntries);
  }
  state.history = list;
}

function recordHistorySnapshot(note, reason, force = false) {
  if (!state.settings.historyEnabled || !note) return false;
  const content = sanitizeNoteHtml(note.content);
  if (!content.trim()) return false;

  const now = Date.now();
  if (!force && reason === 'auto') {
    const intervalMs = state.settings.historySnapshotIntervalMin * 60 * 1000;
    const lastTime = lastAutoSnapshotTimeByNote.get(note.id) || 0;
    const lastContent = lastAutoSnapshotContentByNote.get(note.id) || '';
    if (content === lastContent || now - lastTime < intervalMs) {
      return false;
    }
  }

  // Deduplicate identical latest snapshot for the same note
  const latest = state.history[0];
  if (latest && latest.noteId === note.id && latest.content === content && latest.reason === reason) {
    return false;
  }

  state.history.unshift({
    id: generateId('hist'),
    noteId: note.id,
    reason,
    title: extractNoteSummary(content),
    content,
    theme: note.theme || state.settings.defaultTheme,
    fontSize: note.fontSize || state.settings.defaultFontSize,
    savedAt: now
  });

  if (reason === 'auto') {
    lastAutoSnapshotTimeByNote.set(note.id, now);
    lastAutoSnapshotContentByNote.set(note.id, content);
  }

  pruneHistory();
  return true;
}

async function persistAll() {
  await Promise.all([
    hostStorageSet(STORAGE_KEYS.notes, state.notes),
    hostStorageSet(STORAGE_KEYS.activeId, state.activeNoteId),
    hostStorageSet(STORAGE_KEYS.history, state.history)
  ]);
}

function applyOpacity(opacityPercent) {
  const glassPanel = document.querySelector('.glass-panel');
  if (glassPanel) {
    glassPanel.style.setProperty('--bg-opacity', String(opacityPercent / 100));
  }
}

function renderActiveNote() {
  const note = getActiveNote();
  if (!note) return;

  const idx = state.notes.findIndex((n) => n.id === note.id);
  pageIndicator.textContent = `${idx + 1} / ${state.notes.length}`;

  const theme = VALID_THEMES.includes(note.theme) ? note.theme : state.settings.defaultTheme;
  document.body.className = `theme-${theme}`;
  applyOpacity(state.settings.opacity);

  noteArea.style.fontSize = `${note.fontSize || state.settings.defaultFontSize}px`;
  if (noteArea.innerHTML !== note.content) {
    noteArea.innerHTML = note.content;
  }

  themePopover.querySelectorAll('.swatch-btn').forEach((btn) => {
    btn.classList.toggle('active', btn.dataset.theme === theme);
  });

  if (historyRetentionTag) {
    historyRetentionTag.textContent = formatRetentionLabel(state.settings.historyRetentionDays);
  }
}

function renderPageDrawer() {
  pageListContainer.innerHTML = '';
  if (state.notes.length === 0) {
    pageListContainer.innerHTML = '<div class="drawer-empty">暂无便签</div>';
    return;
  }

  state.notes.forEach((note, index) => {
    const item = document.createElement('div');
    item.className = `drawer-item${note.id === state.activeNoteId ? ' active' : ''}`;

    const dotColor = THEME_DOT_COLORS[note.theme] || THEME_DOT_COLORS.yellow;
    const summary = extractNoteSummary(note.content);
    const timeText = formatTime(note.updatedAt);

    item.innerHTML = `
      <div class="drawer-item-main">
        <span class="item-color-dot" style="background:${dotColor}"></span>
        <div class="item-text-col">
          <div class="item-title"></div>
          <div class="item-meta"><span>#${index + 1}</span><span>${timeText}</span></div>
        </div>
      </div>
      <div class="item-actions">
        <button class="item-action-btn danger" data-action="delete" title="删除此页">删除</button>
      </div>
    `;
    item.querySelector('.item-title').textContent = summary;

    item.addEventListener('click', (e) => {
      if (e.target.closest('[data-action="delete"]')) {
        e.stopPropagation();
        requestDeleteNote(note.id);
        return;
      }
      switchToNote(note.id);
      closeAllDrawers();
    });

    pageListContainer.appendChild(item);
  });
}

function renderHistoryDrawer() {
  pruneHistory();
  historyRetentionTag.textContent = formatRetentionLabel(state.settings.historyRetentionDays);
  historyListContainer.innerHTML = '';

  if (!state.settings.historyEnabled) {
    historyListContainer.innerHTML = '<div class="drawer-empty">历史记录已关闭，可在设置页重新开启。</div>';
    return;
  }

  if (state.history.length === 0) {
    historyListContainer.innerHTML = '<div class="drawer-empty">暂无历史快照<br>编辑停顿或删除便签时将自动保存。</div>';
    return;
  }

  const reasonLabels = {
    auto: '自动快照',
    delete: '删除备份',
    restore: '恢复前备份'
  };

  state.history.forEach((entry) => {
    const item = document.createElement('div');
    item.className = 'drawer-item';
    const dotColor = THEME_DOT_COLORS[entry.theme] || THEME_DOT_COLORS.yellow;
    const badge = reasonLabels[entry.reason] || '快照';

    item.innerHTML = `
      <div class="drawer-item-main">
        <span class="item-color-dot" style="background:${dotColor}"></span>
        <div class="item-text-col">
          <div class="item-title"></div>
          <div class="item-meta">
            <span class="item-badge">${badge}</span>
            <span>${formatTime(entry.savedAt)}</span>
          </div>
        </div>
      </div>
      <div class="item-actions">
        <button class="item-action-btn" data-action="restore" title="恢复为新便签页">恢复</button>
      </div>
    `;
    item.querySelector('.item-title').textContent = entry.title || extractNoteSummary(entry.content);

    item.querySelector('[data-action="restore"]').addEventListener('click', (e) => {
      e.stopPropagation();
      restoreFromHistory(entry);
    });

    historyListContainer.appendChild(item);
  });
}

function closeAllDrawers() {
  pageDrawer.classList.add('hidden');
  historyDrawer.classList.add('hidden');
  themePopover.classList.add('hidden');
}

function syncEditorToActiveNote(allowAutoSnapshot = true) {
  const note = getActiveNote();
  if (!note) return false;
  const html = sanitizeNoteHtml(noteArea.innerHTML);
  if (html === note.content) return false;
  note.content = html;
  note.updatedAt = Date.now();
  if (allowAutoSnapshot) {
    recordHistorySnapshot(note, 'auto', false);
  }
  return true;
}

function scheduleSave() {
  clearTimeout(saveDebounceTimer);
  saveDebounceTimer = setTimeout(async () => {
    if (syncEditorToActiveNote(true)) {
      await persistAll();
    }
  }, 350);
}

async function switchToNote(noteId) {
  clearTimeout(saveDebounceTimer);
  const prevNote = getActiveNote();
  if (prevNote) {
    const changed = syncEditorToActiveNote(false);
    if (changed) {
      recordHistorySnapshot(prevNote, 'auto', true);
    }
  }
  if (!state.notes.some((n) => n.id === noteId)) return;
  state.activeNoteId = noteId;
  renderActiveNote();
  await persistAll();
}

async function addNewNotePage() {
  clearTimeout(saveDebounceTimer);
  const prevNote = getActiveNote();
  if (prevNote && syncEditorToActiveNote(false)) {
    recordHistorySnapshot(prevNote, 'auto', true);
  }
  const created = createEmptyNote(state.settings.defaultTheme, state.settings.defaultFontSize);
  state.notes.unshift(created);
  state.activeNoteId = created.id;
  closeAllDrawers();
  renderActiveNote();
  noteArea.focus();
  await persistAll();
}

function requestDeleteNote(noteId) {
  const target = state.notes.find((n) => n.id === noteId);
  if (!target) return;
  pendingDeleteNoteId = noteId;
  const isOnlyOne = state.notes.length <= 1;
  confirmMessage.textContent = isOnlyOne ? '确定清空并重置这页便签吗？' : '确定要删除这页便签吗？';
  confirmDialog.classList.remove('hidden');
}

async function executeDeleteNote() {
  const targetId = pendingDeleteNoteId;
  pendingDeleteNoteId = '';
  confirmDialog.classList.add('hidden');

  const idx = state.notes.findIndex((n) => n.id === targetId);
  if (idx < 0) return;

  if (targetId === state.activeNoteId) {
    syncEditorToActiveNote(false);
  }

  const target = state.notes[idx];
  recordHistorySnapshot(target, 'delete', true);

  if (state.notes.length <= 1) {
    target.content = '';
    target.updatedAt = Date.now();
  } else {
    state.notes.splice(idx, 1);
    if (state.activeNoteId === targetId) {
      const nextIdx = Math.min(idx, state.notes.length - 1);
      state.activeNoteId = state.notes[nextIdx].id;
    }
  }

  renderActiveNote();
  if (!pageDrawer.classList.contains('hidden')) {
    renderPageDrawer();
  }
  await persistAll();
}

async function restoreFromHistory(entry) {
  if (!entry) return;
  const now = Date.now();
  const restored = {
    id: generateId('note'),
    content: entry.content || '',
    theme: VALID_THEMES.includes(entry.theme) ? entry.theme : state.settings.defaultTheme,
    fontSize: Number(entry.fontSize) || state.settings.defaultFontSize,
    createdAt: now,
    updatedAt: now
  };
  state.notes.unshift(restored);
  state.activeNoteId = restored.id;
  closeAllDrawers();
  renderActiveNote();
  await persistAll();
}

async function applyIncomingSettings(rawSettings) {
  if (!rawSettings || typeof rawSettings !== 'object') return;
  const next = normalizeSettings({ ...state.settings, ...rawSettings });
  const clearTriggered = next.clearHistoryNonce > 0 && next.clearHistoryNonce !== state.lastAppliedClearNonce;

  state.settings = next;
  let needPersistHistory = false;

  if (clearTriggered) {
    state.lastAppliedClearNonce = next.clearHistoryNonce;
    state.history = [];
    lastAutoSnapshotTimeByNote.clear();
    lastAutoSnapshotContentByNote.clear();
    await hostStorageSet(STORAGE_KEYS.clearHistoryNonce, next.clearHistoryNonce);
    needPersistHistory = true;
  } else {
    const prevCount = state.history.length;
    pruneHistory();
    if (state.history.length !== prevCount) {
      needPersistHistory = true;
    }
  }

  applyOpacity(state.settings.opacity);
  if (historyRetentionTag) {
    historyRetentionTag.textContent = formatRetentionLabel(state.settings.historyRetentionDays);
  }
  if (!historyDrawer.classList.contains('hidden')) {
    renderHistoryDrawer();
  }

  await hostStorageSet(STORAGE_KEYS.settings, state.settings);
  if (needPersistHistory) {
    await hostStorageSet(STORAGE_KEYS.history, state.history);
  }
}

function insertImageAtCursor(dataUrl) {
  noteArea.focus();
  const selection = window.getSelection();
  if (!selection || !selection.rangeCount) {
    const img = document.createElement('img');
    img.src = dataUrl;
    noteArea.appendChild(img);
    scheduleSave();
    return;
  }
  const range = selection.getRangeAt(0);
  range.deleteContents();
  const img = document.createElement('img');
  img.src = dataUrl;
  range.insertNode(img);
  range.setStartAfter(img);
  range.setEndAfter(img);
  selection.removeAllRanges();
  selection.addRange(range);
  scheduleSave();
}

function compressAndInsertImage(file) {
  const reader = new FileReader();
  reader.onload = (event) => {
    const img = new Image();
    img.onload = () => {
      const maxDim = 960;
      let width = img.width;
      let height = img.height;
      if (width > maxDim || height > maxDim) {
        if (width > height) {
          height = Math.round((height * maxDim) / width);
          width = maxDim;
        } else {
          width = Math.round((width * maxDim) / height);
          height = maxDim;
        }
      }
      const canvas = document.createElement('canvas');
      canvas.width = width;
      canvas.height = height;
      const ctx = canvas.getContext('2d');
      ctx.drawImage(img, 0, 0, width, height);
      const dataUrl = canvas.toDataURL('image/jpeg', 0.72);
      insertImageAtCursor(dataUrl);
    };
    img.src = event.target.result;
  };
  reader.readAsDataURL(file);
}

function removeContextMenu() {
  if (activeContextMenu) {
    activeContextMenu.remove();
    activeContextMenu = null;
  }
}

async function saveImageToLocal(dataUrl) {
  try {
    if (typeof window.showSaveFilePicker === 'function') {
      const response = await fetch(dataUrl);
      const blob = await response.blob();
      const handle = await window.showSaveFilePicker({
        suggestedName: `note_image_${Date.now()}.jpg`,
        types: [{ description: 'JPEG Image', accept: { 'image/jpeg': ['.jpg', '.jpeg'] } }]
      });
      const writable = await handle.createWritable();
      await writable.write(blob);
      await writable.close();
      return;
    }
  } catch (err) {
    if (err && err.name === 'AbortError') return;
  }
  const link = document.createElement('a');
  link.href = dataUrl;
  link.download = `note_image_${Date.now()}.jpg`;
  document.body.appendChild(link);
  link.click();
  document.body.removeChild(link);
}

function openSettings() {
  if (window.LinDesk?.widget?.openSettings) {
    window.LinDesk.widget.openSettings();
  } else if (window.desktop && typeof window.desktop.openSettings === 'function') {
    window.desktop.openSettings();
  }
}

function migrateLegacyLocalStorageNotes() {
  const migrated = [];
  try {
    const prefix = 'lin_sticky_notes_instance_';
    const suffix = '_content';
    for (let i = 0; i < localStorage.length; i++) {
      const key = localStorage.key(i);
      if (!key || !key.startsWith(prefix) || !key.endsWith(suffix)) continue;
      const content = sanitizeNoteHtml(localStorage.getItem(key) || '');
      if (!content.trim()) continue;
      const instId = key.slice(prefix.length, -suffix.length);
      const theme = localStorage.getItem(`${prefix}${instId}_theme`) || localStorage.getItem('lin_sticky_notes_theme') || 'yellow';
      const fontSize = parseInt(localStorage.getItem(`${prefix}${instId}_fontsize`) || localStorage.getItem('lin_sticky_notes_fontsize'), 10) || 15;
      const now = Date.now() - migrated.length * 1000;
      migrated.push({
        id: generateId('note'),
        content,
        theme: VALID_THEMES.includes(theme) ? theme : 'yellow',
        fontSize,
        createdAt: now,
        updatedAt: now
      });
    }
  } catch (_) {}
  return migrated;
}

function installEvents() {
  noteArea.addEventListener('input', scheduleSave);

  noteArea.addEventListener('paste', (e) => {
    const clipboard = e.clipboardData || window.clipboardData;
    if (!clipboard) return;

    if (clipboard.items) {
      for (const item of clipboard.items) {
        if (item.type && item.type.startsWith('image/')) {
          e.preventDefault();
          const file = item.getAsFile();
          if (file) compressAndInsertImage(file);
          return;
        }
      }
    }

    if (state.settings.plainTextPaste) {
      e.preventDefault();
      const plain = clipboard.getData('text/plain') || '';
      document.execCommand('insertText', false, plain);
      scheduleSave();
    }
  });

  noteArea.addEventListener('dragover', (e) => e.preventDefault());
  noteArea.addEventListener('drop', (e) => {
    const files = e.dataTransfer && e.dataTransfer.files;
    if (files && files.length > 0 && files[0].type.startsWith('image/')) {
      e.preventDefault();
      compressAndInsertImage(files[0]);
    }
  });

  noteArea.addEventListener('contextmenu', (e) => {
    const target = e.target;
    if (!target || target.tagName !== 'IMG') return;
    e.preventDefault();
    e.stopPropagation();
    removeContextMenu();

    const menu = document.createElement('div');
    menu.className = 'custom-context-menu';
    menu.style.left = `${e.clientX}px`;
    menu.style.top = `${e.clientY}px`;

    const saveItem = document.createElement('div');
    saveItem.className = 'custom-context-menu-item';
    saveItem.textContent = '保存图片到本地';
    saveItem.addEventListener('click', () => {
      saveImageToLocal(target.src);
      removeContextMenu();
    });

    const delItem = document.createElement('div');
    delItem.className = 'custom-context-menu-item danger';
    delItem.textContent = '删除图片';
    delItem.addEventListener('click', () => {
      target.remove();
      scheduleSave();
      removeContextMenu();
    });

    menu.appendChild(saveItem);
    menu.appendChild(delItem);
    document.body.appendChild(menu);
    activeContextMenu = menu;
  });

  document.addEventListener('click', (e) => {
    removeContextMenu();
    if (!themePopover.classList.contains('hidden') && !e.target.closest('.theme-popover-wrap')) {
      themePopover.classList.add('hidden');
    }
  });

  noteArea.addEventListener('wheel', (event) => {
    const zoomKey = state.settings.zoomKey || 'all';
    if (zoomKey === 'none') return;
    const match =
      (zoomKey === 'all' && (event.ctrlKey || event.altKey || event.shiftKey)) ||
      (zoomKey === 'ctrl' && event.ctrlKey) ||
      (zoomKey === 'alt' && event.altKey) ||
      (zoomKey === 'shift' && event.shiftKey);
    if (!match) return;

    event.preventDefault();
    const note = getActiveNote();
    if (!note) return;
    const current = note.fontSize || state.settings.defaultFontSize;
    const next = Math.max(10, Math.min(48, current + (event.deltaY < 0 ? 1 : -1)));
    note.fontSize = next;
    noteArea.style.fontSize = `${next}px`;
    hostStorageSet(STORAGE_KEYS.notes, state.notes);
  }, { passive: false });

  document.addEventListener('keydown', (e) => {
    if (e.altKey && (e.key === 'ArrowLeft' || e.key === 'ArrowRight')) {
      if (state.notes.length <= 1) return;
      e.preventDefault();
      const idx = state.notes.findIndex((n) => n.id === state.activeNoteId);
      const nextIdx = e.key === 'ArrowLeft'
        ? (idx - 1 + state.notes.length) % state.notes.length
        : (idx + 1) % state.notes.length;
      switchToNote(state.notes[nextIdx].id);
    } else if (e.key === 'Escape') {
      closeAllDrawers();
      confirmDialog.classList.add('hidden');
    }
  });

  addPageBtn.addEventListener('click', addNewNotePage);
  drawerAddBtn.addEventListener('click', addNewNotePage);

  pageListBtn.addEventListener('click', () => {
    const willOpen = pageDrawer.classList.contains('hidden');
    closeAllDrawers();
    if (willOpen) {
      syncEditorToActiveNote(false);
      renderPageDrawer();
      pageDrawer.classList.remove('hidden');
    }
  });
  closePageDrawerBtn.addEventListener('click', () => pageDrawer.classList.add('hidden'));

  historyBtn.addEventListener('click', () => {
    const willOpen = historyDrawer.classList.contains('hidden');
    closeAllDrawers();
    if (willOpen) {
      syncEditorToActiveNote(false);
      renderHistoryDrawer();
      historyDrawer.classList.remove('hidden');
    }
  });
  closeHistoryDrawerBtn.addEventListener('click', () => historyDrawer.classList.add('hidden'));

  themeDotBtn.addEventListener('click', (e) => {
    e.stopPropagation();
    themePopover.classList.toggle('hidden');
  });

  themePopover.querySelectorAll('.swatch-btn').forEach((btn) => {
    btn.addEventListener('click', async (e) => {
      e.stopPropagation();
      const theme = btn.dataset.theme;
      const note = getActiveNote();
      if (!note || !VALID_THEMES.includes(theme)) return;
      note.theme = theme;
      note.updatedAt = Date.now();
      themePopover.classList.add('hidden');
      renderActiveNote();
      await hostStorageSet(STORAGE_KEYS.notes, state.notes);
    });
  });

  settingsBtn.addEventListener('click', openSettings);
  confirmCancel.addEventListener('click', () => {
    pendingDeleteNoteId = '';
    confirmDialog.classList.add('hidden');
  });
  confirmYes.addEventListener('click', executeDeleteNote);

  window.addEventListener('message', (e) => {
    const data = e.data;
    if (!data || typeof data !== 'object') return;
    if (
      data.type === 'settings_changed' ||
      data.type === 'settings_updated' ||
      data.type === 'linwidget_settings_changed_notification' ||
      data.type === 'linwidget_appearance_changed_notification' ||
      data.type === '__lindesk_settings_save_success__'
    ) {
      const incoming = data.settings || (data.widget && data.widget.settingsValues);
      if (incoming && typeof incoming === 'object') {
        applyIncomingSettings(incoming);
      }
    }
  });
}

async function boot() {
  installEvents();
  await whenDesktopReady();

  const allHost = await hostStorageAll();
  const savedSettings = (allHost && allHost[STORAGE_KEYS.settings]) || (await hostStorageGet(STORAGE_KEYS.settings)) || allHost;
  state.settings = normalizeSettings(savedSettings);
  state.lastAppliedClearNonce = Number((allHost && allHost[STORAGE_KEYS.clearHistoryNonce]) || (await hostStorageGet(STORAGE_KEYS.clearHistoryNonce)) || state.settings.clearHistoryNonce || 0);

  let savedNotes = (allHost && allHost[STORAGE_KEYS.notes]) || (await hostStorageGet(STORAGE_KEYS.notes));
  if (!Array.isArray(savedNotes) || savedNotes.length === 0) {
    const legacy = migrateLegacyLocalStorageNotes();
    savedNotes = legacy.length > 0 ? legacy : [createEmptyNote(state.settings.defaultTheme, state.settings.defaultFontSize)];
  }
  state.notes = savedNotes;

  const savedActiveId = (allHost && allHost[STORAGE_KEYS.activeId]) || (await hostStorageGet(STORAGE_KEYS.activeId));
  state.activeNoteId = state.notes.some((n) => n.id === savedActiveId) ? savedActiveId : state.notes[0].id;

  const savedHistory = (allHost && allHost[STORAGE_KEYS.history]) || (await hostStorageGet(STORAGE_KEYS.history));
  state.history = Array.isArray(savedHistory) ? savedHistory : [];
  pruneHistory();

  renderActiveNote();
  await persistAll();
}

boot().catch((err) => {
  console.error('[Notes] boot failed:', err);
});
