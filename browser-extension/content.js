// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
//
// EZM Camera extension, injected into a page when the person picks a video (context menu
// or the toolbar popup). Copies frames of that <video> into a canvas at up to 30 per
// second, at most 1280x720, encodes them as JPEG and hands them to the service worker
// (background.js), which sends them to EZM. Sends nothing while the video is paused or
// gone, so that EZM shows its fallback image.

'use strict';

(() => {
  if (window.__ezmCameraContent) return;
  window.__ezmCameraContent = true;

  const MAX_WIDTH = 1280;
  const MAX_HEIGHT = 720;
  const FPS = 30;
  const QUALITY = 0.85;
  const SAMPLE_W = 16;
  const SAMPLE_H = 9;
  const MAX_UNACKED = 2;    // frames on their way to EZM: enough to keep the pipe full

  let video = null;
  let port = null;
  let running = false;
  let linkReady = false;
  let encoding = false;     // one frame at a time in the encoder
  let missed = false;       // a video frame came while the encoder or the link was busy
  let unacked = 0;          // frames handed to the service worker, not acknowledged yet
  let lastAck = 0;
  let lastSent = 0;
  let credit = 1;           // frames we may send now (see capture())
  let lastCredit = 0;
  let generation = 0;       // a newer schedule() makes older callbacks stale
  let watchdog = null;
  let lostSince = 0;        // when the video element disappeared
  let blackSince = 0;       // when frames of protected (EME) video started to be black
  let lastHash = '';
  let frozenSince = 0;
  let note = '';
  let announced = false;    // the "sending" notice was shown for this start
  let keepalive = null;
  let canvas = null, ctx = null, sample = null, sampleCtx = null;

  // ---- the videos on this page ----

  function allVideos() {
    return Array.from(document.querySelectorAll('video'));
  }

  function visibleArea(v) {
    const r = v.getBoundingClientRect();
    const w = Math.max(0, Math.min(r.right, innerWidth) - Math.max(r.left, 0));
    const h = Math.max(0, Math.min(r.bottom, innerHeight) - Math.max(r.top, 0));
    return w * h;
  }

  function isPlaying(v) {
    return !v.paused && !v.ended && v.readyState >= 2;
  }

  // The video the person most likely means: playing and largest on screen.
  function bestVideo(exclude) {
    const candidates = allVideos().filter((v) => v !== exclude && v.videoWidth > 0);
    candidates.sort((a, b) => (isPlaying(b) - isPlaying(a)) || (visibleArea(b) - visibleArea(a)));
    return candidates[0] || null;
  }

  function describe(v, index) {
    const label = v.getAttribute('aria-label') || v.title || '';
    return {
      index,
      width: v.videoWidth,
      height: v.videoHeight,
      playing: isPlaying(v),
      visible: visibleArea(v) > 0,
      duration: Number.isFinite(v.duration) ? v.duration : null,
      protected: !!v.mediaKeys,
      label: label.slice(0, 80),
      sending: running && v === video,
    };
  }

  // ---- a small notice on the page ----

  let toastHost = null, toastTimer = null;
  function toast(text, isError) {
    if (!text) return;
    if (!toastHost || !toastHost.isConnected) {
      toastHost = document.createElement('div');
      toastHost.style.cssText = 'all: initial; position: fixed; z-index: 2147483647; right: 16px; bottom: 16px;';
      const shadow = toastHost.attachShadow({ mode: 'closed' });
      shadow.innerHTML = '<style>div{font:13px/1.4 system-ui,-apple-system,"Segoe UI",sans-serif;color:#e8eaed;' +
        'background:#1c1f26;border:1px solid #3a404d;border-left:4px solid #2b6fe0;border-radius:6px;' +
        'padding:10px 14px;max-width:360px;box-shadow:0 4px 16px rgba(0,0,0,.35)}' +
        'div.error{border-left-color:#d93025}b{font-weight:600}</style><div></div>';
      toastHost.box = shadow.querySelector('div');
      document.documentElement.appendChild(toastHost);
    }
    toastHost.box.className = isError ? 'error' : '';
    toastHost.box.textContent = '';
    const title = document.createElement('b');
    title.textContent = 'EZM Camera: ';
    toastHost.box.append(title, text);
    toastHost.style.display = 'block';
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { toastHost.style.display = 'none'; }, isError ? 8000 : 4000);
  }

  // ---- sending ----

  function setNote(text) {
    if (text === note) return;
    note = text;
    if (port) port.postMessage({ type: 'note', message: text });
  }

  function connectPort() {
    port = chrome.runtime.connect({ name: 'ezm-video' });
    port.postMessage({ type: 'hello', title: document.title });
    port.onMessage.addListener((msg) => {
      if (msg.type === 'ack') {
        unacked = Math.max(0, unacked - 1);
        lastAck = Date.now();
        catchUp();
      } else if (msg.type === 'status') {
        const wasReady = linkReady;
        linkReady = !!msg.linkReady;
        if (msg.state === 'error') toast(msg.message, true);
        else if (msg.state === 'sending' && !wasReady && !announced) {
          announced = true;
          toast(msg.message);
        }
      } else if (msg.type === 'stop') {
        finish(msg.message, true, msg.error);
      }
    });
    port.onDisconnect.addListener(() => {
      port = null;
      linkReady = false;
      unacked = 0;
      // The service worker was restarted by the browser: connect again.
      if (running) setTimeout(() => { if (running && !port) connectPort(); }, 500);
    });
  }

  function start(request) {
    const videos = allVideos();
    let chosen = null;
    if (Number.isInteger(request.index)) chosen = videos[request.index] || null;
    if (!chosen && request.srcUrl) chosen = videos.find((v) => v.currentSrc === request.srcUrl || v.src === request.srcUrl) || null;
    if (!chosen) chosen = bestVideo(null);
    if (!chosen) {
      toast('There is no video on this page (or it has not started yet).', true);
      return { ok: false, error: 'no video' };
    }
    if (running) finish('', false);
    video = chosen;
    running = true;
    missed = false;
    lostSince = blackSince = frozenSince = 0;
    lastHash = '';
    note = '';
    announced = false;
    connectPort();
    keepalive = setInterval(() => { if (port) port.postMessage({ type: 'ping' }); }, 20000);
    document.addEventListener('visibilitychange', schedule);
    window.addEventListener('pagehide', onPageHide);
    watchdog = setInterval(check, 500);
    schedule();
    if (video.mediaKeys) toast('This video is protected (DRM); the browser may not allow copying its picture.', false);
    return { ok: true };
  }

  // Stops; tells the service worker unless it told us.
  function finish(message, fromWorker, isError) {
    if (!running) return;
    running = false;
    generation++;
    clearInterval(watchdog);
    clearInterval(keepalive);
    document.removeEventListener('visibilitychange', schedule);
    window.removeEventListener('pagehide', onPageHide);
    if (port) {
      if (!fromWorker) {
        try { port.postMessage({ type: 'stop', message, error: !!isError }); } catch (e) { /* gone */ }
      }
      try { port.disconnect(); } catch (e) { /* gone */ }
      port = null;
    }
    video = null;
    linkReady = false;
    unacked = 0;
    if (message) toast(message, !!isError);
  }

  function onPageHide() {
    finish('', false);
  }

  // Arms the next capture: on each new video frame while the tab is visible; on a timer
  // while it is hidden (requestVideoFrameCallback and requestAnimationFrame stop there).
  function schedule() {
    if (!running || !video) return;
    const token = ++generation;
    const tick = () => {
      if (token !== generation || !running) return;
      schedule(); // the next frame's callback first: encoding may take longer than a frame
      capture();
    };
    if (document.hidden) setTimeout(tick, 1000 / FPS);
    else if ('requestVideoFrameCallback' in HTMLVideoElement.prototype) video.requestVideoFrameCallback(tick);
    else requestAnimationFrame(tick);
  }

  // Twice a second: the element is still there (YouTube replaces or reuses it when it
  // navigates), a lost acknowledgement, a schedule that stalled.
  function check() {
    if (!running) return;
    if (!video || !video.isConnected) {
      const next = bestVideo(video);
      if (next && (isPlaying(next) || next.readyState >= 2)) {
        video = next;
        lostSince = 0;
        toast('Following the new video on this page.');
        schedule();
      } else if (!lostSince) {
        lostSince = Date.now();
      } else if (Date.now() - lostSince > 5000) {
        finish('The video is gone from the page; stopped sending.', false);
      }
      return;
    }
    if (unacked && Date.now() - lastAck > 2000) unacked = 0; // an acknowledgement got lost
    if (video.paused || video.ended) setNote('The video is paused: EZM Camera shows its image.');
    // requestVideoFrameCallback waits while the video is paused; once it plays again it
    // fires. A hidden tab switched timers: make sure a schedule is pending.
    if (isPlaying(video) && performance.now() - lastSent > 1500 && linkReady && !unacked && !encoding) schedule();
  }

  function ensureCanvas(width, height) {
    if (!canvas) {
      canvas = typeof OffscreenCanvas === 'function' ? new OffscreenCanvas(width, height) : document.createElement('canvas');
      ctx = canvas.getContext('2d', { alpha: false });
      sample = typeof OffscreenCanvas === 'function' ? new OffscreenCanvas(SAMPLE_W, SAMPLE_H) : document.createElement('canvas');
      sample.width = SAMPLE_W;
      sample.height = SAMPLE_H;
      sampleCtx = sample.getContext('2d', { willReadFrequently: true });
    }
    if (canvas.width !== width || canvas.height !== height) {
      canvas.width = width;
      canvas.height = height;
    }
  }

  function encode() {
    if (canvas.convertToBlob) return canvas.convertToBlob({ type: 'image/jpeg', quality: QUALITY });
    return new Promise((resolve, reject) =>
      canvas.toBlob((b) => (b ? resolve(b) : reject(new Error('encoding failed'))), 'image/jpeg', QUALITY));
  }

  function toDataUrl(blob) {
    return new Promise((resolve, reject) => {
      const reader = new FileReader();
      reader.onload = () => resolve(reader.result);
      reader.onerror = () => reject(reader.error);
      reader.readAsDataURL(blob);
    });
  }

  // A tiny copy of the frame: all black? the same as the last one?
  function inspect() {
    sampleCtx.drawImage(canvas, 0, 0, SAMPLE_W, SAMPLE_H);
    const px = sampleCtx.getImageData(0, 0, SAMPLE_W, SAMPLE_H).data; // throws for a tainted canvas
    let max = 0;
    let hash = 0;
    for (let i = 0; i < px.length; i += 4) {
      max = Math.max(max, px[i], px[i + 1], px[i + 2]);
      hash = (hash * 31 + px[i] + (px[i + 1] << 8) + (px[i + 2] << 16)) | 0;
    }
    return { black: max < 20, hash: String(hash) };
  }

  async function capture() {
    if (!running || !video || !port || !linkReady) return;
    if (video.paused || video.ended || video.readyState < 2 || !video.videoWidth) return;
    if (encoding || unacked >= MAX_UNACKED) {
      missed = true; // taken as soon as the frame before is out (catchUp)
      return;
    }
    missed = false;
    const now = performance.now();
    // At most FPS frames a second, on average: a token bucket, so that video frames that
    // the browser presents unevenly (16 ms, then 50 ms apart) all get through at 30 fps,
    // and a 60 fps video gives every other frame.
    credit = Math.min(2, credit + ((now - lastCredit) * FPS) / 1000);
    lastCredit = now;
    if (credit < 1) return;
    credit -= 1;
    const scale = Math.min(1, MAX_WIDTH / video.videoWidth, MAX_HEIGHT / video.videoHeight);
    const width = Math.max(2, Math.round(video.videoWidth * scale / 2) * 2);
    const height = Math.max(2, Math.round(video.videoHeight * scale / 2) * 2);
    ensureCanvas(width, height);
    encoding = true;
    lastSent = now;
    try {
      ctx.drawImage(video, 0, 0, width, height);
      const look = inspect();
      // Protected video: the browser hands out black frames.
      if (look.black && video.mediaKeys) {
        if (!blackSince) blackSince = Date.now();
        else if (Date.now() - blackSince > 2000) {
          finish('This video is protected (DRM): the browser does not allow copying its picture, so it cannot be sent.', false, true);
          return;
        }
      } else {
        blackSince = 0;
      }
      // A hidden tab: the browser may stop drawing the video (the picture freezes).
      if (document.hidden && look.hash === lastHash) {
        if (!frozenSince) frozenSince = Date.now();
        if (Date.now() - frozenSince > 1000) {
          setNote('The tab is hidden and the browser stopped drawing the video: show the tab again.');
          return;
        }
      } else {
        frozenSince = 0;
      }
      lastHash = look.hash;
      const blob = await encode();
      const data = await toDataUrl(blob);
      if (!running || !port) return;
      if (!unacked) lastAck = Date.now();
      unacked++;
      port.postMessage({ type: 'frame', data, width, height });
      setNote(document.hidden ? 'Sending (the tab is hidden: the browser may send fewer frames).' : '');
    } catch (e) {
      if (e && e.name === 'SecurityError') {
        finish('This video comes from another website that does not allow copying its picture (no CORS), so the browser blocks it.', false, true);
      } else {
        console.warn('EZM Camera: frame failed', e);
      }
    } finally {
      encoding = false;
      catchUp();
    }
  }

  // A video frame that came while the one before was still being encoded or sent is taken
  // now (the video still shows it, or a newer one), instead of waiting for the next frame:
  // otherwise frames that arrive a little early are lost and the picture stutters.
  function catchUp() {
    if (!missed || encoding || unacked >= MAX_UNACKED) return;
    missed = false;
    Promise.resolve().then(capture); // not a timer: timers of a hidden tab are throttled
  }

  chrome.runtime.onMessage.addListener((msg, from, reply) => {
    if (from.id !== chrome.runtime.id) return false;
    if (msg.type === 'ezm-list') reply({ videos: allVideos().map(describe), title: document.title });
    else if (msg.type === 'ezm-start') reply(start(msg));
    else if (msg.type === 'ezm-stop') {
      finish('Stopped.', false);
      reply({ ok: true });
    }
    return false;
  });
})();
