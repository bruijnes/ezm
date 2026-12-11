// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
//
// EZM Camera extension, offscreen document (chrome.offscreen, reason USER_MEDIA). Holds a
// tab capture (chrome.tabCapture) of the tab whose video goes to EZM, for as long as it is
// sent. Nothing is done with the captured picture: a tab that is being captured counts as
// visible for the browser, so it is not throttled, paused, frozen or discarded when it is
// in the background, minimised, covered or in an energy-saving mode. The frames themselves
// still come from the <video> element (content.js), at its full quality.
//
// Video only: capturing the tab's sound would take it away from the speakers (and from the
// EZM Virtual device the person plays the browser to), so the sound is left alone.

'use strict';

let stream = null;
let tabId = null;
let seq = 0;        // a newer capture() or release() makes a pending capture() give up

function release() {
  seq++;
  const s = stream;
  stream = null;
  tabId = null;
  if (s) for (const track of s.getTracks()) track.stop();
}

// While capturing, tell the worker now and then which tab is held: it releases the capture
// when that tab is not sending any more (for example after the worker itself was restarted
// and missed the stop). This also keeps the worker running.
setInterval(() => {
  if (stream) chrome.runtime.sendMessage({ type: 'keep-awake-alive', tabId }).catch(() => {});
}, 20000);

async function capture(streamId, id) {
  release();
  const my = seq;
  let s;
  try {
    s = await navigator.mediaDevices.getUserMedia({
      audio: false,
      video: {
        mandatory: {
          chromeMediaSource: 'tab',
          chromeMediaSourceId: streamId,
          // Small and slow: only the capture's existence matters. A range (not one fixed
          // size) so that the browser does not resize the captured tab to suit the capture.
          maxWidth: 320,
          maxHeight: 320,
          maxFrameRate: 5,
        },
      },
    });
  } catch (e) {
    return { ok: false, error: (e && (e.message || e.name)) || String(e) };
  }
  if (my !== seq) {
    for (const track of s.getTracks()) track.stop();
    return { ok: false, error: 'superseded' };
  }
  stream = s;
  tabId = id;
  const track = s.getVideoTracks()[0];
  if (track) {
    // The browser ended it: the tab was closed or crashed, or the person stopped it.
    track.addEventListener('ended', () => {
      if (stream !== s) return;
      const endedTab = tabId;
      release();
      chrome.runtime.sendMessage({ type: 'keep-awake-ended', tabId: endedTab }).catch(() => {});
    });
  }
  return { ok: true };
}

chrome.runtime.onMessage.addListener((msg, from, reply) => {
  if (from.id !== chrome.runtime.id || msg.target !== 'offscreen') return false;
  if (msg.type === 'capture') {
    capture(msg.streamId, msg.tabId).then(reply);
    return true;
  }
  if (msg.type === 'release') {
    release();
    reply({ ok: true });
  } else if (msg.type === 'query') {
    const live = !!stream && stream.getVideoTracks().some((t) => t.readyState === 'live');
    reply({ tabId: live ? tabId : null });
  }
  return false;
});
