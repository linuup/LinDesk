// ==========================================================================
// LinDesk Timer Widget — Multi-Mode Hardware Register & Precision Audio Engine
// - Pure light WinUI 3 Fluent acrylic aesthetic, zero dark theme
// - Minimalist Capsule mode: strictly 2 core visual elements (Time + Bezel Action Button)
// - Integrated progress ring bezel hugs the action button, eliminating cluttered dials
// - Two-segment MM : SS hardware-register editing (permanent colon, never empty)
// - Adaptive geometry engine: zero text clipping at any window size
// - Tri-layer audio engine: Web Audio Buffer + Melodic Synth Chime + HTML5 Audio
// - Responsive context menu: horizontal preset pill overlay in Capsule mode
// ==========================================================================

const widget = document.getElementById('timerWidget');
const timeContainer = document.getElementById('timeContainer');
const timeEditor = document.getElementById('timeEditor');
const minInput = document.getElementById('minInput');
const secInput = document.getElementById('secInput');
const actionBtn = document.getElementById('actionBtn');
const resetBtn = document.getElementById('resetBtn');
const soundToggle = document.getElementById('soundToggle');
const audio = document.getElementById('timeEndAudio');

const statusText = document.getElementById('statusText');
const iconPlay = document.getElementById('iconPlay');
const iconPause = document.getElementById('iconPause');
const iconStop = document.getElementById('iconStop');
const iconSoundOn = document.getElementById('iconSoundOn');
const iconSoundOff = document.getElementById('iconSoundOff');

const ringProgress = document.getElementById('ringProgress');
const actionRingProgress = document.getElementById('actionRingProgress');
const contextMenu = document.getElementById('contextMenu');
const menuItems = document.querySelectorAll('.menu-item[data-time]');
const menuResetItem = document.getElementById('menuResetItem');

const capsulePresetBar = document.getElementById('capsulePresetBar');
const capsulePresetBtns = document.querySelectorAll('.capsule-preset-btn[data-time]');
const capsuleResetBtn = document.getElementById('capsuleResetBtn');
const capsuleClosePresetBtn = document.getElementById('capsuleClosePresetBtn');

const MAX_DURATION_SEC = 99 * 60 + 59; // 99:59
const MIN_DURATION_SEC = 1;
const RING_CIRCUMFERENCE = 2 * Math.PI * 54; // ~339.292 (Card mode ring)
const ACTION_RING_CIRCUMFERENCE = 2 * Math.PI * 17.5; // ~109.956 (Capsule mode bezel ring)

// ================= STATE =================
let totalSeconds = 5 * 60;
const savedDuration = parseInt(localStorage.getItem('lindesk_timer_duration'), 10);
if (!isNaN(savedDuration) && savedDuration >= MIN_DURATION_SEC && savedDuration <= MAX_DURATION_SEC) {
  totalSeconds = savedDuration;
}

let remainingMs = totalSeconds * 1000;
let state = 'Ready'; // 'Ready' | 'Running' | 'Paused' | 'Done'
let targetEndTime = 0;
let isEditing = false;
let secBeforeEdit = totalSeconds;

let soundEnabled = localStorage.getItem('lindesk_timer_sound') !== 'off';

// ================= ADAPTIVE GEOMETRY ENGINE (PREVENTS TEXT CLIPPING) =================
function isCapsuleMode() {
  return window.innerHeight <= 110;
}

function fitTimeFontToBox(targetFont, maxW, maxH) {
  let fontSize = Math.max(14, Math.floor(targetFont));
  widget.style.setProperty('--timer-time-font-size', `${fontSize}px`);

  if (!timeEditor) return;

  // Measure actual rendered bounding box to guarantee maximum prominence with zero clipping
  const rect = timeEditor.getBoundingClientRect();
  if (rect.width > 0 && rect.height > 0) {
    if (rect.width > maxW || rect.height > maxH) {
      const shrinkRatio = Math.min(maxW / rect.width, maxH / rect.height) * 0.96;
      fontSize = Math.max(14, Math.floor(fontSize * shrinkRatio));
      widget.style.setProperty('--timer-time-font-size', `${fontSize}px`);
    }
  }
}

function adjustLayout() {
  const w = window.innerWidth || widget.clientWidth || 220;
  const h = window.innerHeight || widget.clientHeight || 240;
  const isCapsule = h <= 110;

  if (isCapsule) {
    // Capsule Mode: minimalist 2-element layout (Large crisp Time on left, proportional Bezel Button on right)
    const padLeft = Math.max(12, Math.min(26, Math.round(w * 0.075)));
    const padRight = Math.max(10, Math.min(22, Math.round(w * 0.055)));
    // Force even pixel sizes for both outer ring and inner button so concentric alignment has zero subpixel offset
    const rawWrap = Math.max(36, Math.min(62, Math.round(h * 0.62)));
    const actionWrapSize = Math.round(rawWrap / 2) * 2;
    const rawBtn = Math.max(22, Math.round(actionWrapSize * 0.64));
    const actionBtnSize = Math.round(rawBtn / 2) * 2;
    const actionIconSize = Math.max(10, Math.round(actionBtnSize * 0.44));

    widget.style.setProperty('--capsule-pad-left', `${padLeft}px`);
    widget.style.setProperty('--capsule-pad-right', `${padRight}px`);
    widget.style.setProperty('--capsule-action-wrap', `${actionWrapSize}px`);
    widget.style.setProperty('--capsule-action-btn', `${actionBtnSize}px`);
    widget.style.setProperty('--capsule-action-icon', `${actionIconSize}px`);

    const actionWrapEl = document.querySelector('.action-btn-wrap');
    if (actionWrapEl) {
      actionWrapEl.style.width = '';
      actionWrapEl.style.height = '';
    }

    // Only keep hover-reveal reset button in wide capsules so compact capsules maximize time size
    const showHoverReset = w >= 235;
    if (resetBtn) {
      resetBtn.style.display = showHoverReset ? 'inline-flex' : 'none';
    }

    const controlsW = actionWrapSize + (showHoverReset ? 32 : 0);
    const gapBetween = 10;
    const maxTimeW = Math.max(56, w - padLeft - padRight - controlsW - gapBetween);
    const maxTimeH = Math.max(24, Math.round(h * 0.72));

    // Estimate generous starting font size (~2.95em width for MM:SS, ~1.12em height)
    const fontFromW = maxTimeW / 2.85;
    const fontFromH = maxTimeH / 1.12;
    const targetFont = Math.min(fontFromW, fontFromH);

    fitTimeFontToBox(targetFont, maxTimeW, maxTimeH);
  } else {
    // Card & Mini Mode: centered ring scaling freely with widget size
    if (resetBtn) {
      resetBtn.style.display = 'inline-flex';
    }
    const actionWrapEl = document.querySelector('.action-btn-wrap');
    if (actionWrapEl) {
      actionWrapEl.style.width = '';
      actionWrapEl.style.height = '';
    }

    const isMini = h <= 185;
    const topBarH = isMini ? 0 : 38;
    const controlsH = isMini ? 40 : 54;
    const stagePadH = 12;

    const availableStageH = Math.max(56, h - topBarH - controlsH - stagePadH);
    const availableStageW = Math.max(56, w - 20);

    // Progress ring wrap scales freely with widget dimensions (no small artificial ceiling)
    const clampedRingSize = Math.max(72, Math.floor(Math.min(availableStageW, availableStageH)));
    widget.style.setProperty('--timer-ring-size', `${clampedRingSize}px`);

    const ringEl = document.querySelector('.progress-ring');
    if (ringEl) {
      ringEl.style.width = '100%';
      ringEl.style.height = '100%';
    }

    // Inner circle diameter of SVG ring (r=54, stroke=5 -> inner diameter ~85.8% of ringSize)
    // Reserve clean visual margin inside the ring (~76% of ringSize for horizontal text box)
    const maxTimeW = clampedRingSize * 0.76;
    const maxTimeH = clampedRingSize * 0.46;

    const fontFromW = maxTimeW / 2.85;
    const fontFromH = maxTimeH / 1.12;
    const targetFont = Math.min(fontFromW, fontFromH);

    fitTimeFontToBox(targetFont, maxTimeW, maxTimeH);
  }
}

// Observe resize on both window and widget container
window.addEventListener('resize', () => {
  hideAllMenus();
  adjustLayout();
});

if (window.ResizeObserver) {
  new ResizeObserver(adjustLayout).observe(widget);
}

// ================= ROBUST TRI-LAYER AUDIO ENGINE =================
let audioCtx = null;
let wavAudioBuffer = null;
let activeSourceNode = null;
let synthChimeTimer = null;

function getAudioContext() {
  if (!audioCtx) {
    const AudioContextClass = window.AudioContext || window.webkitAudioContext;
    if (AudioContextClass) {
      try {
        audioCtx = new AudioContextClass();
      } catch (e) {
        console.warn('[Timer] Web Audio not available:', e);
      }
    }
  }
  return audioCtx;
}

function unlockAudio() {
  const ctx = getAudioContext();
  if (ctx && ctx.state === 'suspended') {
    ctx.resume().catch(() => {});
  }
}

// Preload & decode TimeEnd.wav into an in-memory AudioBuffer
async function preloadWavBuffer() {
  try {
    const res = await fetch('TimeEnd.wav');
    if (!res.ok) return;
    const arrayBuffer = await res.arrayBuffer();
    const ctx = getAudioContext();
    if (ctx) {
      ctx.decodeAudioData(arrayBuffer, (decoded) => {
        wavAudioBuffer = decoded;
      }, (err) => {
        console.warn('[Timer] decodeAudioData error, will use synth chime:', err);
      });
    }
  } catch (err) {
    console.warn('[Timer] Failed to fetch TimeEnd.wav, will use synth chime:', err);
  }
}

// Gentle melodic alert chime synthesized via Web Audio oscillators
function playSynthesizedChimeNote(freq, startTime, duration, gainLevel = 0.22) {
  const ctx = getAudioContext();
  if (!ctx || ctx.state !== 'running') return;

  try {
    const osc1 = ctx.createOscillator();
    const osc2 = ctx.createOscillator();
    const gain = ctx.createGain();

    osc1.type = 'sine';
    osc1.frequency.setValueAtTime(freq, startTime);

    osc2.type = 'triangle';
    osc2.frequency.setValueAtTime(freq * 2, startTime); // Subtle overtone

    gain.gain.setValueAtTime(0.001, startTime);
    gain.gain.exponentialRampToValueAtTime(gainLevel, startTime + 0.02);
    gain.gain.exponentialRampToValueAtTime(0.0001, startTime + duration);

    osc1.connect(gain);
    osc2.connect(gain);
    gain.connect(ctx.destination);

    osc1.start(startTime);
    osc2.start(startTime);
    osc1.stop(startTime + duration + 0.05);
    osc2.stop(startTime + duration + 0.05);
  } catch (e) {}
}

function playSingleMelodicChime() {
  const ctx = getAudioContext();
  if (!ctx || ctx.state !== 'running') return;

  const now = ctx.currentTime;
  // Four-tone chime sequence: D5 -> F#5 -> A5 -> D6
  playSynthesizedChimeNote(587.33, now + 0.00, 0.40, 0.25);
  playSynthesizedChimeNote(739.99, now + 0.12, 0.40, 0.25);
  playSynthesizedChimeNote(880.00, now + 0.24, 0.50, 0.28);
  playSynthesizedChimeNote(1174.66, now + 0.36, 0.85, 0.32);
}

function playSound() {
  if (!soundEnabled) return;

  unlockAudio();
  const ctx = getAudioContext();

  // 1. Play decoded WAV buffer via Web Audio API if ready
  if (ctx && ctx.state === 'running' && wavAudioBuffer) {
    try {
      if (activeSourceNode) {
        try { activeSourceNode.stop(); } catch (e) {}
        activeSourceNode.disconnect();
      }
      activeSourceNode = ctx.createBufferSource();
      activeSourceNode.buffer = wavAudioBuffer;
      activeSourceNode.loop = true;

      const gainNode = ctx.createGain();
      gainNode.gain.setValueAtTime(0.65, ctx.currentTime);
      activeSourceNode.connect(gainNode);
      gainNode.connect(ctx.destination);

      activeSourceNode.start(0);
    } catch (e) {
      console.warn('[Timer] BufferSource playback error:', e);
    }
  } else {
    // 2. Fallback to repeating melodic synthesized chime
    if (!synthChimeTimer) {
      playSingleMelodicChime();
      synthChimeTimer = setInterval(() => {
        if (state === 'Done' && soundEnabled) {
          playSingleMelodicChime();
        } else {
          clearInterval(synthChimeTimer);
          synthChimeTimer = null;
        }
      }, 1800);
    }
  }

  // 3. Concurrently trigger HTML5 audio tag as extra layer
  if (audio) {
    try {
      audio.currentTime = 0;
      audio.loop = true;
      audio.play().catch(() => {});
    } catch (e) {}
  }
}

function stopSound() {
  // Stop Web Audio Buffer Source
  if (activeSourceNode) {
    try {
      activeSourceNode.stop();
      activeSourceNode.disconnect();
    } catch (e) {}
    activeSourceNode = null;
  }

  // Stop Synthesizer Chime
  if (synthChimeTimer) {
    clearInterval(synthChimeTimer);
    synthChimeTimer = null;
  }

  // Stop HTML5 Audio
  if (audio) {
    try {
      audio.pause();
      audio.currentTime = 0;
    } catch (e) {}
  }
}

function playSoundPreview() {
  unlockAudio();
  const ctx = getAudioContext();
  if (ctx && ctx.state === 'running') {
    const now = ctx.currentTime;
    playSynthesizedChimeNote(880.0, now, 0.15, 0.22);
  }
}

// User-gesture unlock listeners across entire document
['pointerdown', 'keydown', 'wheel', 'touchstart'].forEach((evt) => {
  document.addEventListener(evt, unlockAudio, { passive: true, once: false });
});

function syncSoundUI() {
  if (iconSoundOn) iconSoundOn.style.display = soundEnabled ? 'block' : 'none';
  if (iconSoundOff) iconSoundOff.style.display = soundEnabled ? 'none' : 'block';
  if (soundToggle) {
    soundToggle.classList.toggle('muted', !soundEnabled);
    soundToggle.title = soundEnabled ? '结束提示音已开启，点击静音' : '已静音，点击开启提示音';
  }
}

if (soundToggle) {
  soundToggle.addEventListener('click', (e) => {
    e.stopPropagation();
    soundEnabled = !soundEnabled;
    localStorage.setItem('lindesk_timer_sound', soundEnabled ? 'on' : 'off');
    if (!soundEnabled) {
      stopSound();
    } else {
      playSoundPreview();
    }
    syncSoundUI();
  });
}

// Preload audio assets once DOM is ready
preloadWavBuffer();

// ================= WORKER FOR DRIFT-FREE COUNTDOWN =================
const workerBlob = new Blob([`
  let timerId = null;
  self.onmessage = function(e) {
    if (e.data === 'start') {
      if (timerId) clearInterval(timerId);
      timerId = setInterval(() => postMessage('tick'), 30);
    } else if (e.data === 'stop') {
      clearInterval(timerId);
      timerId = null;
    }
  };
`], { type: 'application/javascript' });
const timerWorker = new Worker(URL.createObjectURL(workerBlob));

timerWorker.onmessage = function (e) {
  if (e.data !== 'tick' || state !== 'Running') return;

  const now = Date.now();
  remainingMs = Math.max(0, targetEndTime - now);
  updateDisplay(remainingMs);

  if (remainingMs <= 0) {
    timerWorker.postMessage('stop');
    setState('Done');
    updateDisplay(0);
  }
};

// ================= FORMATTING & DISPLAY SYNC =================
function pad2(num) {
  return Math.max(0, Math.min(99, Math.floor(num))).toString().padStart(2, '0');
}

function splitMinSec(sec) {
  const safe = Math.max(0, Math.min(MAX_DURATION_SEC, Math.floor(sec)));
  return {
    m: pad2(Math.floor(safe / 60)),
    s: pad2(safe % 60)
  };
}

function triggerRejectFeedback() {
  if (!timeEditor) return;
  timeEditor.classList.remove('input-rejected');
  void timeEditor.offsetWidth;
  timeEditor.classList.add('input-rejected');
  clearTimeout(window.__rejectTimer);
  window.__rejectTimer = setTimeout(() => {
    timeEditor.classList.remove('input-rejected');
  }, 260);
}

function updateDisplay(msOverride) {
  const ms = msOverride !== undefined ? msOverride : remainingMs;
  const displaySec = state === 'Running' ? Math.ceil(ms / 1000) : Math.round(ms / 1000);

  if (!isEditing) {
    const parts = splitMinSec(displaySec);
    minInput.value = parts.m;
    secInput.value = parts.s;
  }

  const ratio = totalSeconds > 0 ? Math.max(0, Math.min(1, ms / (totalSeconds * 1000))) : 0;

  // 1. Update Card mode central ring
  if (ringProgress) {
    if (state === 'Done' || state === 'Ready') {
      ringProgress.style.strokeDashoffset = 0;
    } else {
      ringProgress.style.strokeDashoffset = RING_CIRCUMFERENCE * (1 - ratio);
    }
  }

  // 2. Update Capsule mode action bezel ring
  if (actionRingProgress) {
    if (state === 'Done' || state === 'Ready') {
      actionRingProgress.style.strokeDashoffset = 0;
    } else {
      actionRingProgress.style.strokeDashoffset = ACTION_RING_CIRCUMFERENCE * (1 - ratio);
    }
  }

  syncControlButtons();
}

function syncControlButtons() {
  if (resetBtn) {
    const canReset = state === 'Running' || state === 'Paused' || state === 'Done' || Math.round(remainingMs / 1000) !== totalSeconds;
    resetBtn.disabled = !canReset;
  }
}

// ================= STATE MACHINE =================
const STATE_LABELS = {
  Ready: '就绪',
  Running: '计时中',
  Paused: '已暂停',
  Done: '时间到'
};

function setState(newState) {
  if (state === 'Done' && newState !== 'Done') {
    stopSound();
  }

  state = newState;
  widget.className = `widget state-${newState.toLowerCase()}`;
  if (statusText) {
    statusText.textContent = STATE_LABELS[newState] || '就绪';
  }

  iconPlay.style.display = 'none';
  iconPause.style.display = 'none';
  iconStop.style.display = 'none';

  const ro = (state === 'Running' || state === 'Done');
  minInput.readOnly = ro;
  secInput.readOnly = ro;
  if (timeEditor) {
    timeEditor.classList.toggle('is-readonly', ro);
  }

  if (state === 'Ready' || state === 'Paused') {
    iconPlay.style.display = 'block';
    actionBtn.title = state === 'Paused' ? '继续计时' : '开始计时';
  } else if (state === 'Running') {
    iconPause.style.display = 'block';
    actionBtn.title = '暂停计时';
  } else if (state === 'Done') {
    iconStop.style.display = 'block';
    actionBtn.title = '停止提醒并重置';
    playSound();
  }

  syncControlButtons();
}

function startTimer() {
  unlockAudio();
  if (isEditing) {
    commitSegmentedEdit();
  }
  if (remainingMs <= 0) {
    remainingMs = totalSeconds * 1000;
  }
  targetEndTime = Date.now() + remainingMs;
  setState('Running');
  timerWorker.postMessage('start');
}

function pauseTimer() {
  timerWorker.postMessage('stop');
  remainingMs = Math.max(0, targetEndTime - Date.now());
  setState('Paused');
  updateDisplay(remainingMs);
}

function resetTimer() {
  timerWorker.postMessage('stop');
  stopSound();
  remainingMs = totalSeconds * 1000;
  setState('Ready');
  updateDisplay(remainingMs);
}

function applyDuration(seconds) {
  const clamped = Math.max(MIN_DURATION_SEC, Math.min(MAX_DURATION_SEC, Math.round(seconds)));
  totalSeconds = clamped;
  remainingMs = totalSeconds * 1000;
  localStorage.setItem('lindesk_timer_duration', totalSeconds);
  timerWorker.postMessage('stop');
  setState('Ready');
  updateDisplay(remainingMs);
}

// ================= FIXED 2-SEGMENT HARDWARE REGISTER EDITING =================
function commitSegmentedEdit() {
  isEditing = false;
  if (timeEditor) timeEditor.classList.remove('is-focused');

  if (state === 'Running') {
    updateDisplay();
    return;
  }

  const m = parseInt(minInput.value, 10) || 0;
  const s = parseInt(secInput.value, 10) || 0;
  const nextSec = m * 60 + s;

  if (nextSec >= MIN_DURATION_SEC) {
    applyDuration(Math.min(MAX_DURATION_SEC, nextSec));
  } else {
    // Disallow 00:00 — restore previous valid duration with rejection shake
    triggerRejectFeedback();
    applyDuration(secBeforeEdit >= MIN_DURATION_SEC ? secBeforeEdit : 60);
  }
}

function setupSegmentRegister(seg, maxVal, otherSeg, isMinuteSeg) {
  seg.dataset.fresh = '1';

  seg.addEventListener('focus', () => {
    if (state === 'Running' || state === 'Done') {
      seg.blur();
      return;
    }
    unlockAudio();
    if (!isEditing) {
      isEditing = true;
      secBeforeEdit = Math.round(remainingMs / 1000) || totalSeconds;
    }
    if (timeEditor) timeEditor.classList.add('is-focused');
    seg.dataset.fresh = '1';
    setTimeout(() => {
      if (document.activeElement === seg) {
        seg.select();
      }
    }, 0);
  });

  seg.addEventListener('mouseup', (e) => {
    // Keep 2 digits selected on click so typing replaces cleanly
    if (seg.dataset.fresh === '1') {
      e.preventDefault();
      seg.select();
    }
  });

  seg.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') {
      e.preventDefault();
      seg.blur();
      return;
    }

    if (e.key === 'Escape') {
      e.preventDefault();
      isEditing = false;
      if (timeEditor) timeEditor.classList.remove('is-focused');
      const parts = splitMinSec(secBeforeEdit);
      minInput.value = parts.m;
      secInput.value = parts.s;
      seg.blur();
      updateDisplay();
      return;
    }

    // Switch between MM and SS with arrows or colon
    if (isMinuteSeg && (e.key === ':' || e.key === 'ArrowRight')) {
      e.preventDefault();
      otherSeg.focus();
      return;
    }
    if (!isMinuteSeg && e.key === 'ArrowLeft') {
      e.preventDefault();
      otherSeg.focus();
      return;
    }
    if (e.key === 'Tab') {
      return;
    }

    // ArrowUp / ArrowDown increments or decrements this segment directly
    if (e.key === 'ArrowUp' || e.key === 'ArrowDown') {
      e.preventDefault();
      const cur = parseInt(seg.value, 10) || 0;
      const delta = e.key === 'ArrowUp' ? 1 : -1;
      const next = (cur + delta + (maxVal + 1)) % (maxVal + 1);
      seg.value = pad2(next);
      seg.dataset.fresh = '1';
      seg.select();
      return;
    }

    // Backspace / Delete resets this segment to "00" (never empty!)
    if (e.key === 'Backspace' || e.key === 'Delete') {
      e.preventDefault();
      seg.value = '00';
      seg.dataset.fresh = '1';
      seg.select();
      return;
    }

    // Digits 0-9 shift into the 2-digit register
    if (/^[0-9]$/.test(e.key) && !e.ctrlKey && !e.metaKey && !e.altKey) {
      e.preventDefault();
      const digit = e.key;
      if (seg.dataset.fresh === '1') {
        seg.value = '0' + digit;
        seg.dataset.fresh = '0';
        seg.select();
      } else {
        const tens = seg.value.slice(-1);
        let combined = parseInt(tens + digit, 10) || 0;
        if (combined > maxVal) {
          combined = maxVal;
        }
        seg.value = pad2(combined);
        seg.dataset.fresh = '1';
        seg.select();
      }
      return;
    }

    // Block all letters, symbols, spaces
    e.preventDefault();
    triggerRejectFeedback();
  });

  // Fallback for IME / virtual keyboard / paste: always enforce 2 digits
  seg.addEventListener('input', () => {
    const digits = seg.value.replace(/[^0-9]/g, '');
    if (!digits) {
      seg.value = '00';
      triggerRejectFeedback();
    } else {
      const num = Math.min(maxVal, parseInt(digits.slice(-2), 10) || 0);
      seg.value = pad2(num);
    }
    seg.select();
  });

  seg.addEventListener('paste', (e) => {
    e.preventDefault();
    const raw = (e.clipboardData || window.clipboardData).getData('text') || '';
    if (raw.includes(':')) {
      const [mStr, sStr] = raw.split(':');
      const mDigits = (mStr || '').replace(/[^0-9]/g, '');
      const sDigits = (sStr || '').replace(/[^0-9]/g, '');
      if (!mDigits && !sDigits) {
        triggerRejectFeedback();
        return;
      }
      minInput.value = pad2(Math.min(99, parseInt(mDigits, 10) || 0));
      secInput.value = pad2(Math.min(59, parseInt(sDigits, 10) || 0));
      seg.dataset.fresh = '1';
      seg.select();
      return;
    }
    const digits = raw.replace(/[^0-9]/g, '');
    if (!digits) {
      triggerRejectFeedback();
      return;
    }
    const num = Math.min(maxVal, parseInt(digits.slice(0, 2), 10) || 0);
    seg.value = pad2(num);
    seg.dataset.fresh = '1';
    seg.select();
  });

  seg.addEventListener('blur', () => {
    setTimeout(() => {
      if (document.activeElement !== minInput && document.activeElement !== secInput) {
        if (isEditing) {
          commitSegmentedEdit();
        }
      }
    }, 10);
  });
}

setupSegmentRegister(minInput, 99, secInput, true);
setupSegmentRegister(secInput, 59, minInput, false);

// ================= MOUSE WHEEL QUICK ADJUSTMENT =================
if (timeContainer) {
  timeContainer.addEventListener('wheel', (e) => {
    if (state === 'Running' || state === 'Done') return;
    e.preventDefault();
    unlockAudio();

    if (isEditing) {
      commitSegmentedEdit();
    }

    const overSeconds = e.target === secInput || e.shiftKey;
    const step = overSeconds ? 10 : 60;
    const direction = e.deltaY < 0 ? 1 : -1;
    const currentSec = Math.round(remainingMs / 1000);
    const nextSec = Math.max(MIN_DURATION_SEC, Math.min(MAX_DURATION_SEC, currentSec + direction * step));

    if (nextSec !== currentSec) {
      applyDuration(nextSec);
    }
  }, { passive: false });
}

// ================= BUTTON CONTROLS =================
actionBtn.addEventListener('click', (e) => {
  e.stopPropagation();
  unlockAudio();
  if (state === 'Ready' || state === 'Paused') {
    startTimer();
  } else if (state === 'Running') {
    pauseTimer();
  } else if (state === 'Done') {
    resetTimer();
  }
});

if (resetBtn) {
  resetBtn.addEventListener('click', (e) => {
    e.stopPropagation();
    unlockAudio();
    resetTimer();
  });
}

widget.addEventListener('click', () => {
  if (state === 'Done') {
    resetTimer();
  }
});

// ================= KEYBOARD SHORTCUTS =================
document.addEventListener('keydown', (e) => {
  if (isEditing || document.activeElement === minInput || document.activeElement === secInput) return;

  if (e.code === 'Space') {
    e.preventDefault();
    unlockAudio();
    if (state === 'Ready' || state === 'Paused') {
      startTimer();
    } else if (state === 'Running') {
      pauseTimer();
    } else if (state === 'Done') {
      resetTimer();
    }
  } else if (e.key === 'r' || e.key === 'R') {
    e.preventDefault();
    unlockAudio();
    resetTimer();
  }
});

// ================= CONTEXT MENUS (CAPSULE HORIZONTAL & CARD VERTICAL) =================
function hideAllMenus() {
  if (contextMenu) contextMenu.classList.remove('show');
  if (capsulePresetBar) capsulePresetBar.classList.remove('show');
}

document.addEventListener('click', (e) => {
  if (e.button !== 2) {
    if (!capsulePresetBar || !capsulePresetBar.contains(e.target)) {
      hideAllMenus();
    }
  }
});

widget.addEventListener('contextmenu', (e) => {
  e.preventDefault();
  unlockAudio();

  // In Capsule mode: open horizontal preset bar overlay inside capsule bounds
  if (isCapsuleMode()) {
    if (contextMenu) contextMenu.classList.remove('show');
    if (capsulePresetBar) {
      capsulePresetBar.classList.toggle('show');
    }
    return;
  }

  // In Card / Mini mode: open vertical acrylic context menu clamped to viewport
  if (capsulePresetBar) capsulePresetBar.classList.remove('show');
  if (!contextMenu) return;

  let x = e.clientX;
  let y = e.clientY;

  contextMenu.style.visibility = 'hidden';
  contextMenu.classList.add('show');
  const rect = contextMenu.getBoundingClientRect();

  if (x + rect.width > window.innerWidth - 6) {
    x = Math.max(6, window.innerWidth - rect.width - 6);
  }
  if (y + rect.height > window.innerHeight - 6) {
    y = Math.max(6, window.innerHeight - rect.height - 6);
  }

  contextMenu.style.left = `${x}px`;
  contextMenu.style.top = `${y}px`;
  contextMenu.style.visibility = '';
});

// Card menu handlers
menuItems.forEach((item) => {
  item.addEventListener('click', (e) => {
    e.stopPropagation();
    unlockAudio();
    const min = parseInt(item.getAttribute('data-time'), 10);
    if (!isNaN(min) && min > 0) {
      applyDuration(min * 60);
    }
    hideAllMenus();
  });
});

if (menuResetItem) {
  menuResetItem.addEventListener('click', (e) => {
    e.stopPropagation();
    unlockAudio();
    resetTimer();
    hideAllMenus();
  });
}

// Capsule horizontal preset handlers
capsulePresetBtns.forEach((btn) => {
  btn.addEventListener('click', (e) => {
    e.stopPropagation();
    unlockAudio();
    const min = parseInt(btn.getAttribute('data-time'), 10);
    if (!isNaN(min) && min > 0) {
      applyDuration(min * 60);
    }
    hideAllMenus();
  });
});

if (capsuleResetBtn) {
  capsuleResetBtn.addEventListener('click', (e) => {
    e.stopPropagation();
    unlockAudio();
    resetTimer();
    hideAllMenus();
  });
}

if (capsuleClosePresetBtn) {
  capsuleClosePresetBtn.addEventListener('click', (e) => {
    e.stopPropagation();
    hideAllMenus();
  });
}

// ================= HOST SETTINGS IPC =================
window.addEventListener('message', (event) => {
  const data = event && event.data;
  if (!data || typeof data !== 'object') return;

  if (data.type === 'settings_changed' || data.type === 'linwidget_appearance_changed_notification') {
    const settings = data.settings;
    if (!settings || typeof settings !== 'object') return;

    if (settings.defaultDuration !== undefined) {
      const dur = parseInt(settings.defaultDuration, 10);
      if (!isNaN(dur) && dur >= MIN_DURATION_SEC && dur <= MAX_DURATION_SEC) {
        totalSeconds = dur;
        localStorage.setItem('lindesk_timer_duration', totalSeconds);
        if (state === 'Ready') {
          remainingMs = totalSeconds * 1000;
          updateDisplay(remainingMs);
        }
      }
    }

    if (typeof settings.soundEnabled === 'string') {
      soundEnabled = settings.soundEnabled !== 'off';
      localStorage.setItem('lindesk_timer_sound', soundEnabled ? 'on' : 'off');
      if (!soundEnabled) {
        stopSound();
      }
      syncSoundUI();
    }
  }
});

// ================= INIT =================
syncSoundUI();
setState('Ready');
updateDisplay(remainingMs);
adjustLayout();
