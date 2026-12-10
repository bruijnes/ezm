// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
//
// EZM Camera extension, service worker. Holds the WebSocket to EZM (ws://127.0.0.1:<port>,
// so that EZM sees this extension's origin, which web pages cannot fake) and forwards the
// JPEG frames the content script (content.js) takes from the chosen <video>.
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

// ---- status (for the popup, the badge and the page's toast) ----

function setStatus(state, message) {
  status = { state, message, fps: currentFps(), title: sender ? sender.title : '', ezm: ezmState };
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

// ---- the sending tab ----

function stopSending(message, state = 'idle') {
  const old = sender;
  sender = null;
  closeSocket();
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
  if (from.id !== chrome.runtime.id || !(from.url || '').startsWith(chrome.runtime.getURL('popup.html'))) return false; // the popup only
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
