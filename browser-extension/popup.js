// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
//
// EZM Camera extension, toolbar popup: the pairing code, the state, and the videos on the
// current page to pick from (for sites whose own right-click menu hides the browser's).

'use strict';

const DEFAULT_PORT = 47851;
const $ = (id) => document.getElementById(id);
let tab = null;

function formatTime(seconds) {
  if (seconds === null) return 'live';
  const s = Math.round(seconds);
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const pad = (n) => String(n).padStart(2, '0');
  return h ? `${h}:${pad(m)}:${pad(s % 60)}` : `${m}:${pad(s % 60)}`;
}

function showStatus(status) {
  const state = (status && status.state) || 'idle';
  $('status').className = 'status ' + state;
  let text = (status && status.message) || (state === 'idle' ? 'Not sending.' : '');
  if (state === 'sending' && status.fps) text += ` (${status.fps} fps)`;
  $('status-text').textContent = text;
  // Whether the browser treats the tab as being captured (see offscreen.js).
  const awake = state === 'sending' || state === 'waiting' ? status.keepAwake : null;
  $('awake').hidden = !(awake && awake.text);
  $('awake').textContent = awake ? awake.text : '';
  $('awake').className = 'awake ' + (awake ? awake.state : '');
  $('stop').hidden = !(state === 'sending' || state === 'waiting');
}

async function refreshStatus() {
  try {
    showStatus(await chrome.runtime.sendMessage({ type: 'status' }));
  } catch (e) {
    showStatus(null);
  }
}

async function loadPairing() {
  const { pairingCode = '', port = DEFAULT_PORT } = await chrome.storage.local.get(['pairingCode', 'port']);
  $('port').value = port;
  $('pairing').hidden = !!pairingCode;
  $('change').hidden = !pairingCode;
  $('paired').textContent = pairingCode ? 'Paired with EZM.' : '';
  if (!pairingCode) $('code').focus();
  return pairingCode;
}

async function savePairing() {
  const code = $('code').value.replace(/[\s-]/g, '').toUpperCase();
  if (code.length < 4) {
    $('code').focus();
    return;
  }
  await chrome.storage.local.set({ pairingCode: code });
  await chrome.runtime.sendMessage({ type: 'reconnect' });
  $('code').value = '';
  await loadPairing();
  listVideos();
}

async function listVideos() {
  const list = $('videos');
  const note = $('videos-note');
  list.textContent = '';
  note.textContent = '';
  if (!tab || tab.id === undefined) return;
  let result;
  try {
    await chrome.scripting.executeScript({ target: { tabId: tab.id }, files: ['content.js'] });
    result = await chrome.tabs.sendMessage(tab.id, { type: 'ezm-list' });
  } catch (e) {
    note.textContent = 'This page cannot be used (browser pages and the extension store are off-limits).';
    return;
  }
  const videos = (result && result.videos) || [];
  if (!videos.length) {
    note.textContent = 'No video on this page. Videos inside embedded frames from other sites are not listed: open the video on its own site.';
    return;
  }
  const paired = !!(await chrome.storage.local.get('pairingCode')).pairingCode;
  videos.sort((a, b) => (b.playing - a.playing) || (b.width * b.height - a.width * a.height));
  for (const v of videos) {
    const li = document.createElement('li');
    const info = document.createElement('div');
    info.className = 'info';
    const name = document.createElement('div');
    name.className = 'name';
    name.textContent = v.label || (videos.length === 1 ? (result.title || 'Video') : `Video ${v.index + 1}`);
    const meta = document.createElement('div');
    meta.className = 'meta';
    const parts = [];
    parts.push(v.width ? `${v.width}x${v.height}` : 'not loaded');
    parts.push(v.playing ? 'playing' : 'paused');
    if (v.duration !== null || v.playing) parts.push(formatTime(v.duration));
    if (!v.visible) parts.push('off screen');
    if (v.protected) parts.push('protected (DRM)');
    meta.textContent = parts.join(' · ');
    info.append(name, meta);
    const button = document.createElement('button');
    button.textContent = v.sending ? 'Sending' : 'Send';
    button.className = v.sending ? '' : 'primary';
    button.disabled = v.sending || !paired || !v.width;
    button.addEventListener('click', async () => {
      await chrome.tabs.sendMessage(tab.id, { type: 'ezm-start', index: v.index });
      setTimeout(() => { refreshStatus(); listVideos(); }, 300);
    });
    li.append(info, button);
    list.append(li);
  }
  if (!paired) note.textContent = 'Pair with EZM first (above).';
}

document.addEventListener('DOMContentLoaded', async () => {
  [tab] = await chrome.tabs.query({ active: true, currentWindow: true });
  $('save').addEventListener('click', savePairing);
  $('code').addEventListener('keydown', (e) => { if (e.key === 'Enter') savePairing(); });
  $('change').addEventListener('click', () => {
    $('pairing').hidden = false;
    $('code').focus();
  });
  $('stop').addEventListener('click', async () => {
    await chrome.runtime.sendMessage({ type: 'stop' });
    refreshStatus();
    listVideos();
  });
  $('save-port').addEventListener('click', async () => {
    const port = Number($('port').value);
    if (!(port >= 1024 && port <= 65535)) return;
    await chrome.storage.local.set({ port });
    await chrome.runtime.sendMessage({ type: 'reconnect' });
  });
  chrome.storage.onChanged.addListener((changes, area) => {
    if (area === 'session' && changes.status) showStatus(changes.status.newValue);
  });
  await loadPairing();
  refreshStatus();
  listVideos();
  setInterval(refreshStatus, 1000);
});
