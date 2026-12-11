// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
//
// EZM Camera extension, service worker. Holds the WebSocket to EZM (ws://127.0.0.1:<port>,
// so that EZM sees this extension's origin, which web pages cannot fake) and forwards the
// JPEG frames the content script (content.js) takes from the chosen <video>.
//
// While EZM takes the frames, the sending tab is also captured (chrome.tabCapture, held by
// offscreen.js) and marked not auto-discardable. A captured tab counts as visible for the
// browser: it is not throttled, its video is not paused or slowed, and it is not frozen,
// put to sleep or discarded when it is in the background, minimised, covered or in an
// energy/memory saving mode. The browser shows its "being captured" icon on the tab.
//
// Protocol (EZM's side: app/src/BrowserVideo.cpp, core/include/ezm/WebSocket.h):
//   -> "EZM-HELLO 1 <pairing code>" first, then binary JPEG frames
//   <- "EZM-WELCOME 1", "EZM-STATE source=<image|browser> camera=<on|off>"
//   EZM closes with 4001 (wrong pairing code) or 4002 (another browser took over).

'use strict';

const DEFAULT_PORT = 47851;
const CLOSE_BAD_CODE = 4001;
const CLOSE_REPLACED = 4002;
const MAX_BUFFERED = 2 * 1024 * 1024; // drop frames rather than queue behind a slow link

let sender = null;      // { port, tabId, frameId, title }
let socket = null;
let connecting = 0;     // connect() generation: a newer call makes an older one give up
let sendChain = Promise.resolve(); // frames go out in order
let welcomed = false;
let retryTimer = null;
let ezmState = null;    // { source, camera } from EZM
let sentTimes = [];     // when frames went out, for the frame rate
let lastStatusWrite = 0;
let status = { state: 'idle', message: '' };
let awake = { tabId: null, state: 'off', message: '' }; // the tab capture (keepTabAwake)
let awakeGeneration = 0;
let awakeChain = Promise.resolve(); // capture operations, one after the other
let discardGuard;       // { tabId, previous } while autoDiscardable is off; undefined: not loaded

// ---- status (for the popup, the badge and the page's toast) ----

function setStatus(state, message) {
  status = { state, message, fps: currentFps(), title: sender ? sender.title : '', ezm: ezmState, keepAwake: describeAwake() };
  lastStatusWrite = Date.now();
  chrome.storage.session.set({ status }).catch(() => {});
  const badge = { sending: 'ON', error: '!', waiting: '…' }[state] || '';
  chrome.action.setBadgeText({ text: badge }).catch(() => {});
  chrome.action.setBadgeBackgroundColor({ color: state === 'error' ? '#b3261e' : '#2b6fe0' }).catch(() => {});
  chrome.contextMenus.update('ezm-stop', { visible: !!sender }).catch(() => {});
  if (sender) {
    try { sender.port.postMessage({ type: 'status', state, message, linkReady: isReady() }); } catch (e) { /* gone */ }
  }
}

function currentFps() {
  const now = Date.now();
  sentTimes = sentTimes.filter((t) => now - t <= 1000);
  return sentTimes.length;
}

function isReady() {
  return !!socket && socket.readyState === WebSocket.OPEN && welcomed;
}

function describeEzmState() {
  if (!ezmState) return '';
  if (ezmState.camera !== 'on') return 'EZM Camera is off: turn it on in EZM (Camera > Enable EZM Camera).';
  if (ezmState.source !== 'browser') return 'EZM Camera shows its image: choose Camera > Source: Browser video in EZM.';
  return '';
}

// For the popup: { state, text } or null.
function describeAwake() {
  if (!sender) return null;
  switch (awake.state) {
    case 'on': return { state: 'on', text: 'Tab kept awake (capturing).' };
    case 'starting': return { state: 'starting', text: 'Keeping the tab awake...' };
    case 'failed': return { state: 'failed', text: 'Tab not kept awake: ' + awake.message };
    case 'ended': return { state: 'failed', text: 'Tab no longer kept awake: ' + awake.message };
    default: return null;
  }
}

function sendingMessage() {
  return describeEzmState() || 'Sending to EZM Camera.';
}

// ---- settings ----

async function settings() {
  const { pairingCode = '', port = DEFAULT_PORT } = await chrome.storage.local.get(['pairingCode', 'port']);
  return { pairingCode, port: Number(port) || DEFAULT_PORT };
}

// ---- the WebSocket to EZM ----

function closeSocket() {
  clearTimeout(retryTimer);
  retryTimer = null;
  if (socket) {
    const s = socket;
    socket = null;
    s.onopen = s.onmessage = s.onclose = s.onerror = null;
    try { s.close(1000); } catch (e) { /* already closed */ }
  }
  welcomed = false;
  ezmState = null;
}

async function connect() {
  const generation = ++connecting;
  closeSocket();
  if (!sender) return;
  const { pairingCode, port } = await settings();
  if (generation !== connecting || !sender) return; // superseded or stopped meanwhile
  closeSocket();
  if (!pairingCode) {
    stopSending('Enter the pairing code from EZM first: click the EZM Camera button in the toolbar.', 'error');
    return;
  }
  setStatus('waiting', 'Connecting to EZM...');
  let s;
  try {
    s = new WebSocket(`ws://127.0.0.1:${port}/ezm-camera`);
  } catch (e) {
    setStatus('error', 'Cannot connect to EZM: ' + e.message);
    return;
  }
  s.binaryType = 'arraybuffer';
  socket = s;
  let opened = false;
  s.onopen = () => {
    opened = true;
    s.send('EZM-HELLO 1 ' + pairingCode);
  };
  s.onmessage = (event) => {
    if (typeof event.data !== 'string') return;
    if (event.data.startsWith('EZM-WELCOME')) {
      welcomed = true;
      setStatus('sending', sendingMessage());
      if (sender) keepTabAwake(sender.tabId);
    } else if (event.data.startsWith('EZM-STATE ')) {
      const state = {};
      for (const part of event.data.slice(10).split(' ')) {
        const [k, v] = part.split('=');
        state[k] = v;
      }
      ezmState = state;
      if (welcomed) setStatus('sending', sendingMessage());
    }
  };
  s.onclose = (event) => {
    if (socket !== s) return;
    socket = null;
    welcomed = false;
    if (event.code === CLOSE_BAD_CODE) {
      stopSending('EZM refused the pairing code. Enter the code from EZM\'s Camera menu in this extension (toolbar button).', 'error');
      return;
    }
    if (event.code === CLOSE_REPLACED) {
      stopSending('Another browser is sending to EZM Camera now.', 'idle');
      return;
    }
    if (!sender) return;
    releaseTab(); // kept awake again once EZM takes frames again
    setStatus('waiting', opened
      ? 'Lost the connection to EZM; trying again...'
      : 'EZM is not reachable. Is EZM running, with Camera > Enable EZM Camera on? Trying again...');
    retryTimer = setTimeout(connect, 3000);
  };
}

function forwardFrame(dataUrl) {
  if (!isReady() || socket.bufferedAmount > MAX_BUFFERED) return Promise.resolve(false);
  const s = socket;
  // A data: URL turns into bytes natively (faster than atob in a loop).
  const bytes = fetch(dataUrl).then((r) => r.arrayBuffer());
  // Sent in the order they came, whichever conversion finishes first.
  const sent = sendChain.then(() => bytes).then((data) => {
    if (s !== socket || s.readyState !== WebSocket.OPEN) return false;
    s.send(data);
    sentTimes.push(Date.now());
    return true;
  }).catch(() => false);
  sendChain = sent;
  return sent;
}

// ---- keeping the sending tab awake ----

// Memory Saver / sleeping tabs must not discard the tab. The tab's own setting comes back
// when sending stops (kept in session storage, in case this worker is restarted meanwhile).
async function loadDiscardGuard() {
  if (discardGuard === undefined) {
    const stored = await chrome.storage.session.get('discardGuard').catch(() => ({}));
    if (discardGuard === undefined) discardGuard = stored.discardGuard || null;
  }
}

let discardChain = Promise.resolve(); // one change of the tab's setting at a time

function protectFromDiscarding(tabId) {
  discardChain = discardChain.then(async () => {
    await loadDiscardGuard();
    if (discardGuard && discardGuard.tabId === tabId) return;
    await restoreNow();
    if (!sender || sender.tabId !== tabId) return; // stopped or replaced meanwhile
    try {
      const tab = await chrome.tabs.get(tabId);
      discardGuard = { tabId, previous: tab.autoDiscardable !== false };
      chrome.storage.session.set({ discardGuard }).catch(() => {});
      await chrome.tabs.update(tabId, { autoDiscardable: false });
    } catch (e) { /* the tab is gone */ }
  });
  return discardChain;
}

async function restoreNow() {
  await loadDiscardGuard();
  const guard = discardGuard;
  if (!guard) return;
  discardGuard = null;
  chrome.storage.session.remove('discardGuard').catch(() => {});
  if (guard.previous) await chrome.tabs.update(guard.tabId, { autoDiscardable: true }).catch(() => {});
}

function restoreDiscarding() {
  discardChain = discardChain.then(restoreNow);
  return discardChain;
}

async function hasOffscreen() {
  const contexts = await chrome.runtime.getContexts({ contextTypes: ['OFFSCREEN_DOCUMENT'] });
  return contexts.length > 0;
}

let creatingOffscreen = null;
async function ensureOffscreen() {
  if (await hasOffscreen()) return;
  if (!creatingOffscreen) {
    creatingOffscreen = chrome.offscreen.createDocument({
      url: 'offscreen.html',
      reasons: ['USER_MEDIA'],
      justification: 'Captures the tab whose video is sent to EZM Camera, so that the browser does not throttle, pause or discard it while it is in the background.',
    }).finally(() => { creatingOffscreen = null; });
  }
  await creatingOffscreen;
}

// An answer within 5 s, or an error: a stuck capture page must not block releaseTab().
function toOffscreen(message) {
  let timer;
  const timeout = new Promise((resolve, reject) => {
    timer = setTimeout(() => reject(new Error('the capture page does not answer')), 5000);
  });
  return Promise.race([chrome.runtime.sendMessage(Object.assign({ target: 'offscreen' }, message)), timeout])
    .finally(() => clearTimeout(timer));
}

// The tab capture of a tab that was just released can take a moment to clear in the
// browser ("active stream"): try once more.
async function captureTab(tabId, generation) {
  for (let attempt = 0; ; attempt++) {
    try {
      const streamId = await chrome.tabCapture.getMediaStreamId({ targetTabId: tabId });
      if (generation !== awakeGeneration) return;
      const result = await toOffscreen({ type: 'capture', streamId, tabId });
      if (!result || !result.ok) throw new Error(result ? result.error : 'no answer from the capture page');
      return;
    } catch (e) {
      if (attempt > 0 || !/active stream/i.test((e && e.message) || '')) throw e;
      await new Promise((resolve) => setTimeout(resolve, 500));
      if (generation !== awakeGeneration) return;
    }
  }
}

function awakeFailure(e) {
  const text = (e && e.message) || String(e);
  if (/invoked|activeTab/i.test(text)) {
    return 'the browser allows this only right after a click on this tab: start sending again from the right-click menu or the toolbar button.';
  }
  if (/active stream/i.test(text)) return 'something else is capturing this tab already.';
  return text;
}

function refreshStatus() {
  if (sender) setStatus(status.state, status.message);
}

// Captures the tab (video only, see offscreen.js) until releaseTab(). The browser allows it
// after the person's click on this tab (context menu or toolbar button: activeTab), which
// lasts until the tab loads another page. Sending goes on without it if it is refused.
function keepTabAwake(tabId) {
  const generation = ++awakeGeneration;
  awake = { tabId, state: 'starting', message: '' };
  refreshStatus();
  awakeChain = awakeChain.then(async () => {
    if (generation !== awakeGeneration) return;
    try {
      await ensureOffscreen();
      const current = await toOffscreen({ type: 'query' });
      if (!current || current.tabId !== tabId) await captureTab(tabId, generation);
      if (generation !== awakeGeneration) return; // releaseTab() follows in the chain
      awake = { tabId, state: 'on', message: '' };
    } catch (e) {
      if (generation !== awakeGeneration) return;
      console.warn('EZM Camera: cannot keep the tab awake', e);
      awake = { tabId, state: 'failed', message: awakeFailure(e) };
      chrome.offscreen.closeDocument().catch(() => {}); // nothing to hold
    }
    refreshStatus();
  });
  return awakeChain;
}

function releaseTab() {
  const generation = ++awakeGeneration;
  const had = awake.state !== 'off';
  awake = { tabId: null, state: 'off', message: '' };
  if (had) refreshStatus();
  awakeChain = awakeChain.then(async () => {
    if (generation !== awakeGeneration) return; // a newer keepTabAwake() takes over
    try {
      if (!(await hasOffscreen())) return;
      await toOffscreen({ type: 'release' }).catch(() => {});
      if (generation === awakeGeneration) await chrome.offscreen.closeDocument();
    } catch (e) { /* already closed */ }
  });
  return awakeChain;
}

// The capture ended by itself: the tab was closed or crashed, or it was stopped from the
// browser's own controls. Sending goes on; the popup says so.
function onCaptureEnded(tabId) {
  if (awake.tabId !== tabId || awake.state !== 'on') return;
  awake = { tabId, state: 'ended', message: 'the tab capture was stopped. The browser may slow the video down while the tab is hidden.' };
  refreshStatus();
}

// The capture page's heartbeat: a capture of a tab that is not sending (any more) is
// released, after a grace period for a tab that reconnects after a worker restart.
let orphanSince = 0;
function onCaptureAlive(tabId) {
  if (sender && sender.tabId === tabId) {
    orphanSince = 0;
    return;
  }
  if (!orphanSince) orphanSince = Date.now();
  else if (Date.now() - orphanSince > 15000) {
    orphanSince = 0;
    releaseTab();
    if (!sender) restoreDiscarding();
  }
}

// ---- the sending tab ----

function stopSending(message, state = 'idle') {
  const old = sender;
  sender = null;
  closeSocket();
  releaseTab();
  restoreDiscarding();
  if (old) {
    try { old.port.postMessage({ type: 'stop', message, error: state === 'error' }); } catch (e) { /* gone */ }
    try { old.port.disconnect(); } catch (e) { /* gone */ }
  }
  setStatus(state, message || '');
}

chrome.runtime.onConnect.addListener((port) => {
  if (port.name !== 'ezm-video' || !port.sender || !port.sender.tab) return;
  // One video at a time: a new one replaces the old.
  if (sender) stopSending('Another video is being sent now.');
  sender = { port, tabId: port.sender.tab.id, frameId: port.sender.frameId, title: port.sender.tab.title || '' };
  protectFromDiscarding(sender.tabId);
  port.onMessage.addListener((msg) => {
    if (!sender || sender.port !== port) return;
    if (msg.type === 'frame') {
      forwardFrame(msg.data).then((sent) => {
        try { port.postMessage({ type: 'ack', sent }); } catch (e) { /* gone */ }
        if (Date.now() - lastStatusWrite > 1000 && isReady()) setStatus('sending', sendingMessage());
      });
    } else if (msg.type === 'ping') {
      // Keeps this worker and the connection alive while the video is paused (EZM drops
      // a connection that has been silent for a minute).
      if (isReady()) socket.send('EZM-PING');
    } else if (msg.type === 'hello') {
      sender.title = msg.title || sender.title;
    } else if (msg.type === 'note') {
      // The content script's own state (paused, hidden tab, ...), for the popup.
      if (isReady()) setStatus('sending', msg.message || sendingMessage());
    } else if (msg.type === 'stop') {
      stopSending(msg.message || '', msg.error ? 'error' : 'idle');
    }
  });
  port.onDisconnect.addListener(() => {
    if (sender && sender.port === port) stopSending('');
  });
  connect();
});

// ---- the context menu and the popup ----

function createMenus() {
  chrome.contextMenus.removeAll(() => {
    // "page" and "frame" too: on YouTube the player covers the <video> with its own
    // elements, so the browser's menu there is not a video menu.
    chrome.contextMenus.create({ id: 'ezm-send', title: 'Send video to EZM Camera', contexts: ['video', 'page', 'frame'] });
    chrome.contextMenus.create({ id: 'ezm-stop', title: 'Stop sending to EZM Camera', contexts: ['all'], visible: false });
  });
}
chrome.runtime.onInstalled.addListener(createMenus);
chrome.runtime.onStartup.addListener(createMenus);

async function startInTab(tabId, frameId, request) {
  await chrome.scripting.executeScript({ target: { tabId, frameIds: [frameId] }, files: ['content.js'] });
  return chrome.tabs.sendMessage(tabId, Object.assign({ type: 'ezm-start' }, request), { frameId });
}

chrome.contextMenus.onClicked.addListener(async (info, tab) => {
  if (!tab || tab.id === undefined) return;
  if (info.menuItemId === 'ezm-stop') {
    stopSending('Stopped.');
    return;
  }
  if (info.menuItemId !== 'ezm-send') return;
  const { pairingCode } = await settings();
  if (!pairingCode) {
    setStatus('error', 'Enter the pairing code from EZM first.');
    chrome.action.openPopup().catch(() => {});
    return;
  }
  const request = { srcUrl: info.mediaType === 'video' ? info.srcUrl : '' };
  try {
    await startInTab(tab.id, info.frameId || 0, request);
  } catch (e) {
    // A frame from another site (an embedded player) is out of reach: try the page itself.
    try {
      if (!info.frameId) throw e;
      await startInTab(tab.id, 0, request);
    } catch (e2) {
      setStatus('error', 'This page cannot be used (' + e2.message + ').');
    }
  }
});

chrome.runtime.onMessage.addListener((msg, from, reply) => {
  if (from.id !== chrome.runtime.id) return false;
  if ((from.url || '').startsWith(chrome.runtime.getURL('offscreen.html'))) {
    if (msg.type === 'keep-awake-ended') onCaptureEnded(msg.tabId);
    else if (msg.type === 'keep-awake-alive') onCaptureAlive(msg.tabId);
    return false;
  }
  if (!(from.url || '').startsWith(chrome.runtime.getURL('popup.html'))) return false; // the popup only
  if (msg.type === 'stop') {
    stopSending('Stopped.');
    reply({ ok: true });
  } else if (msg.type === 'status') {
    reply(Object.assign({}, status, { fps: currentFps(), tabId: sender ? sender.tabId : null }));
  } else if (msg.type === 'reconnect') {
    if (sender) connect(); // new pairing code or port
    reply({ ok: true });
  }
  return false;
});

setStatus('idle', '');

// This worker was (re)started. A tab that was sending connects again within a second; if
// none does, a tab capture or discard protection left from before is not needed any more.
setTimeout(() => {
  if (sender) return;
  releaseTab();
  restoreDiscarding();
}, 10000);
