// Montage — the page a reviewer opens for live review in a browser (render/WebRtcReview.h): asks for their name and the
// passphrase, plays the Program over WebRTC with the timecode of the frame shown, and sends notes, drawings and a
// pointer back over a data channel. No scripts, styles or fonts from anywhere else.
#include "render/WebRtcReview.h"

namespace montage::output {

const char* browserReviewPage() {
    return R"html(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Montage live review</title>
<style>
:root { color-scheme: dark; --fg: #e8e8ea; --dim: #9a9aa2; --bg: #121214; --panel: #1d1d21; --line: #34343a; --accent: #0a84ff; }
* { box-sizing: border-box; }
body { margin: 0; background: var(--bg); color: var(--fg); font: 15px/1.4 system-ui, -apple-system, "Segoe UI", sans-serif; }
[hidden] { display: none !important; }
#join { max-width: 22rem; margin: 12vh auto; padding: 1.5rem; background: var(--panel); border: 1px solid var(--line); border-radius: 10px; }
#join h1 { margin: 0 0 1rem; font-size: 1.25rem; font-weight: 600; }
label { display: block; margin: .75rem 0 .25rem; color: var(--dim); font-size: .85rem; }
input { width: 100%; padding: .55rem .6rem; border-radius: 6px; border: 1px solid var(--line); background: var(--bg); color: var(--fg); font: inherit; }
button { padding: .5rem .8rem; border-radius: 6px; border: 1px solid var(--line); background: #2a2a30; color: var(--fg); font: inherit; cursor: pointer; }
button.on, #join button { background: var(--accent); border-color: var(--accent); color: #fff; }
#join button { width: 100%; margin-top: 1.25rem; }
#joinError { color: #ff6961; min-height: 1.2em; margin: .75rem 0 0; }
#noteError { color: #ff6961; margin: 0; padding: 0 .75rem; background: var(--panel); font-size: .9rem; }
#noteError:empty { display: none; }
main { display: grid; grid-template-rows: 1fr auto auto auto auto; height: 100vh; height: 100dvh; }
#stage { position: relative; background: #000; min-height: 0; }
#video { width: 100%; height: 100%; object-fit: contain; display: block; }
#ink { position: absolute; touch-action: none; }
#held { position: absolute; pointer-events: none; background: #000; }
#heldTag { position: absolute; left: .5rem; top: .5rem; padding: .2rem .45rem; border-radius: 4px; background: rgba(0, 0, 0, .7); font: 600 .9rem/1.2 ui-monospace, Menlo, Consolas, monospace; pointer-events: none; }
#pointers { position: absolute; inset: 0; pointer-events: none; }
.pointer { position: absolute; width: 14px; height: 14px; margin: -7px 0 0 -7px; border-radius: 50%; border: 2px solid #fff; }
.pointer span { position: absolute; left: 16px; top: -4px; white-space: nowrap; font-size: 12px; text-shadow: 0 0 3px #000; }
#bar { display: flex; flex-wrap: wrap; gap: .5rem; align-items: center; padding: .5rem .75rem; background: var(--panel); border-top: 1px solid var(--line); }
#tc { font: 600 1.15rem/1 ui-monospace, "SF Mono", Menlo, Consolas, monospace; min-width: 8.5rem; }
#state { margin-left: auto; color: var(--dim); font-size: .85rem; }
#noteForm { display: flex; flex-wrap: wrap; gap: .5rem; padding: .5rem .75rem; background: var(--panel); }
#notes { margin: 0; padding: 0 .75rem .5rem 2rem; max-height: 22vh; overflow: auto; background: var(--panel); font-size: .9rem; }
#notes li { margin: .2rem 0; }
#notes .tc { font-family: ui-monospace, Menlo, Consolas, monospace; color: var(--dim); margin-right: .5rem; }
#notes .sent { color: var(--dim); margin-left: .5rem; }
#live { background: var(--accent); border-color: var(--accent); color: #fff; }
#noteAt { align-self: center; color: var(--dim); font-size: .85rem; white-space: nowrap; }
#noteAt b { font-family: ui-monospace, Menlo, Consolas, monospace; color: var(--fg); font-weight: 600; }
#note { flex: 1 1 10rem; min-width: 0; }
/* (phones and tablets: inputs of 16 px or more, which their browsers do not zoom into, and buttons a finger can hit) */
input { font-size: max(16px, 1em); }
@media (pointer: coarse) { button { min-height: 44px; min-width: 44px; } #noteAt button { min-height: 40px; } }
@media (max-width: 480px) { #bar { gap: .4rem; padding: .4rem .5rem; } #tc { min-width: 0; font-size: 1rem; } #noteForm { flex-wrap: wrap; padding: .4rem .5rem; } #notes { padding-left: 1.6rem; } }
@media (max-height: 480px) and (orientation: landscape) { #notes { max-height: 14vh; } #bar { padding: .25rem .5rem; } }
</style>
</head>
<body>
<form id="join" autocomplete="on">
  <h1>Montage live review</h1>
  <label for="author">Your name</label>
  <input id="author" name="name" autocomplete="name" maxlength="100" required>
  <label for="pass">Passphrase</label>
  <input id="pass" type="password" autocomplete="current-password" maxlength="79" required>
  <button type="submit">Watch</button>
  <p id="joinError" role="alert"></p>
</form>
<main id="review" hidden>
  <div id="stage">
    <video id="video" playsinline autoplay></video>
    <canvas id="held" hidden></canvas>
    <span id="heldTag" hidden></span>
    <canvas id="ink"></canvas>
    <div id="pointers"></div>
  </div>
  <div id="bar">
    <span id="tc" title="The timecode of the frame shown">--:--:--:--</span>
    <button type="button" id="hold" title="Hold the frame shown, to look at it or step back through the last moments (scroll or swipe over the picture, or the arrow keys)">Hold</button>
    <button type="button" id="live" hidden title="Follow the live picture again">Back to live</button>
    <button type="button" id="sound">Sound off</button>
    <button type="button" id="draw" title="Draw on the picture; the drawing goes with your next note">Draw</button>
    <button type="button" id="clear">Clear drawing</button>
    <button type="button" id="point" title="Show the others where you point">Point</button>
    <button type="button" id="full">Full screen</button>
    <span id="state" role="status"></span>
  </div>
  <form id="noteForm">
    <input id="note" placeholder="A note on the frame shown (Enter to send)" maxlength="10000" autocomplete="off">
    <span id="noteAt" hidden>at <b></b> <button type="button" id="repin" title="Put this note on the frame shown now instead">This frame</button></span>
    <button type="submit">Add note</button>
  </form>
  <p id="noteError" role="alert"></p>
  <ol id="notes"></ol>
</main>
<script src="/review.js"></script>
</body>
</html>
)html";
}

const char* browserReviewScript() {
    return R"js('use strict';
(() => {
  const $ = (id) => document.getElementById(id);
  // What the page knows, kept where automatic checks can read it.
  const state = {
    stage: 'idle', error: '', author: '', fps: [25, 1], sequence: 0, color: '#ff3b30', codec: '',
    frame: -1, tc: '', shownSequence: 0, rtp: null, presented: 0, timing: '', hdr: false, rung: null,
    tags: new Map(), tagOrder: [], notes: new Map(), strokes: [], onFrame: [],
    // Pictures shown before their frame's tag came (it travels on the data channel, which can be later than the
    // picture): waited for a second, by RTP timestamp; `pending` the one on screen.
    waiting: new Map(), pending: null,
    pc: null, dc: null, session: null, pass: '',
    // Following the live picture, or holding a frame (`held`: the frame looked at, from `history`, the last moments
    // shown, newest last), or away (the page hidden or the picture scrolled out of view). `broughtBack`: how often
    // Montage brought this page back to the live picture.
    following: true, away: false, held: null, history: [], broughtBack: 0,
    // The note being written: the frame it is on, fixed when it was begun (null: none begun).
    draft: null,
    // 10-bit codecs this browser says it decodes (best first), codecs that played nothing here and are not asked for
    // again, and each time that happened.
    tenBit: [], avoid: [], fallbacks: [], sentHdr: false,
  };
  window.__montage = state;

  const say = (text) => { $('state').textContent = text; };
  const newId = () => (crypto.randomUUID ? crypto.randomUUID()
    : Array.from(crypto.getRandomValues(new Uint8Array(16)), (b) => b.toString(16).padStart(2, '0')).join(''));

  function gathered(pc, ms) {
    if (pc.iceGatheringState === 'complete') return Promise.resolve();
    return new Promise((done) => {
      const t = setTimeout(done, ms);
      pc.addEventListener('icegatheringstatechange', () => {
        if (pc.iceGatheringState === 'complete') { clearTimeout(t); done(); }
      });
    });
  }

  async function join(author, pass) {
    state.author = author; state.pass = pass; state.stage = 'joining'; state.error = '';
    const auth = { Authorization: 'Bearer ' + pass };
    const r = await fetch('/config', { headers: auth, cache: 'no-store' });
    if (r.status === 401) { state.stage = 'refused'; throw new Error('Wrong passphrase'); }
    if (!r.ok) throw new Error((await r.text()) || r.statusText);
    const cfg = await r.json();
    state.fps = cfg.fps; state.sequence = cfg.sequence;
    await leave();  // (an earlier try's)
    // HDR (PQ or HLG) where this browser says it decodes it, in 10-bit HEVC or VP9; SDR otherwise.
    state.tenBit = cfg.hdr ? (await tenBitCodecs(cfg)).filter((c) => !state.avoid.includes(c)) : [];
    state.hdr = state.tenBit.length > 0;
    const pc = new RTCPeerConnection({ iceServers: cfg.iceServers || [], iceTransportPolicy: cfg.iceTransportPolicy || 'all' });
    state.pc = pc;
    pc.addTransceiver('video', { direction: 'recvonly' });
    pc.addTransceiver('audio', { direction: 'recvonly' });
    const dc = pc.createDataChannel('montage');
    state.dc = dc;
    dc.onopen = () => { dc.send(JSON.stringify({ t: 'hi', author })); state.lastTold = null; told(); };
    dc.onmessage = (e) => { try { message(JSON.parse(e.data)); } catch (err) { /* not ours */ } };
    const stream = new MediaStream();
    pc.ontrack = (e) => {
      stream.addTrack(e.track);
      // As little buffering as the browser allows: this is live.
      if ('jitterBufferTarget' in e.receiver) e.receiver.jitterBufferTarget = 0;
      else if ('playoutDelayHint' in e.receiver) e.receiver.playoutDelayHint = 0;
      $('video').srcObject = stream;
    };
    pc.onconnectionstatechange = () => {
      if (state.pc !== pc) return;  // (one let go for another)
      state.stage = pc.connectionState;
      status();
      if (pc.connectionState === 'connected') watchDecoding(pc);
    };
    await pc.setLocalDescription(await pc.createOffer());
    await gathered(pc, 2000);
    // (the 10-bit codecs this browser takes, best first, and the codecs that played nothing here)
    const ask = [];
    if (state.hdr) ask.push('hdr=1', 'tenbit=' + state.tenBit.join(','));
    if (state.avoid.length) ask.push('avoid=' + state.avoid.join(','));
    const w = await fetch('/whep' + (ask.length ? '?' + ask.join('&') : ''), { method: 'POST', headers: { ...auth, 'Content-Type': 'application/sdp' }, body: pc.localDescription.sdp });
    if (w.status === 401) { state.stage = 'refused'; throw new Error('Wrong passphrase'); }
    if (w.status !== 201) throw new Error((await w.text()) || ('The review refused: ' + w.status));
    state.session = w.headers.get('Location');
    await pc.setRemoteDescription({ type: 'answer', sdp: await w.text() });
    // (not waited for: playing begins only once pictures arrive, and the page is the review's from the answer on,
    // saying how its connection goes; muted where the browser will not play sound unasked)
    const v = $('video');
    v.muted = false;
    $('sound').textContent = 'Sound off';
    v.play().catch(() => { v.muted = true; $('sound').textContent = 'Sound on'; v.play().catch(() => {}); });
    watchFrames();
  }
  state.join = join;

  // Lets go of the connection there is (its session ended at Montage too).
  async function leave() {
    const pc = state.pc, session = state.session;
    state.pc = null; state.dc = null; state.session = null;
    if (pc) pc.close();
    if (session) await fetch(session, { method: 'DELETE', headers: { Authorization: 'Bearer ' + state.pass } }).catch(() => {});
  }

  // A browser that says it decodes a codec and then decodes nothing of it (a decoder that refuses the 10-bit profile,
  // say): when its packets have been coming for 4 s with no picture decoded, it joins again without that codec, as
  // often as there are others to try. Notes and the note being written stay as they are.
  function watchDecoding(pc) {
    if (pc.decodingWatched) return;
    pc.decodingWatched = true;
    let firstPackets = 0;
    const tick = setInterval(async () => {
      if (state.pc !== pc || pc.connectionState !== 'connected') { if (state.pc !== pc) clearInterval(tick); return; }
      let packets = 0, decoded = 0;
      try {
        (await pc.getStats()).forEach((s) => {
          if (s.type === 'inbound-rtp' && s.kind === 'video') { packets += s.packetsReceived || 0; decoded += s.framesDecoded || 0; }
        });
      } catch (e) { return; }
      if (decoded > 0) { clearInterval(tick); return; }
      if (packets < 60) return;
      if (!firstPackets) firstPackets = performance.now();
      if (performance.now() - firstPackets < 4000) return;
      clearInterval(tick);
      const codec = state.codec;
      if (!codec || state.avoid.includes(codec) || state.fallbacks.length >= 4) {
        state.error = 'This browser decodes none of the pictures sent'; say(state.error);
        return;
      }
      state.fallbacks.push({ codec, hdr: state.sentHdr, why: packets + ' packets came, no picture was decoded' });
      state.avoid.push(codec);
      try { await join(state.author, state.pass); } catch (err) { state.error = err.message; say(err.message); }
    }, 1000);
  }

  // The 10-bit codecs this browser's WebRTC decodes, HEVC (Main 10) and VP9 (profile 2), where it says it plays the
  // transfer too: HEVC first where it decodes it without much power (in hardware, as phones do), VP9 first otherwise.
  async function tenBitCodecs(cfg) {
    if (!navigator.mediaCapabilities || !window.RTCRtpReceiver || !RTCRtpReceiver.getCapabilities) return [];
    const codecs = (RTCRtpReceiver.getCapabilities('video') || { codecs: [] }).codecs;
    const found = [];
    for (const [name, type] of [['hevc', 'video/H265'], ['vp9', 'video/VP9']]) {
      if (!codecs.some((c) => c.mimeType.toLowerCase() === type.toLowerCase() && /profile-id=2/.test(c.sdpFmtpLine || ''))) continue;
      try {
        const info = await navigator.mediaCapabilities.decodingInfo({ type: 'webrtc', video: {
          contentType: type, width: cfg.width, height: cfg.height, bitrate: 8e6, framerate: cfg.fps[0] / cfg.fps[1],
          transferFunction: cfg.hdr, colorGamut: 'rec2020' } });
        if (info.supported) found.push({ name, efficient: !!info.powerEfficient });
      } catch (e) { /* not this one */ }
    }
    const hevc = found.find((f) => f.name === 'hevc');
    if (hevc && !hevc.efficient) found.reverse();
    return found.map((f) => f.name);
  }

  function status() {
    const live = { connected: 'Live', connecting: 'Connecting…', failed: 'The connection failed', disconnected: 'Connection lost…', closed: 'Ended',
      expired: 'This review link has expired' };
    let text = live[state.stage] || state.stage || '';
    if (state.stage === 'connected' && !state.following && state.held) text = 'Holding ' + state.held.tc + ' (not following the live picture)';
    else if (state.stage === 'connected' && state.rung) {
      text += state.rung.hdr ? ', HDR' : '';
      if (state.rung.i > 0) text += ', ' + state.rung.w + ' × ' + state.rung.h + ' for this connection';
    }
    say(text);
  }

  function message(m) {
    if (m.t === 'f') {
      const r = m.r >>> 0;
      const tag = { f: m.f, tc: m.tc, seq: m.seq, at: performance.now() };
      state.tags.set(r, tag);
      state.tagOrder.push(r);
      while (state.tagOrder.length > 600) state.tags.delete(state.tagOrder.shift());
      // (a picture already shown that waited for it: told now, and the frame on screen named)
      if (state.pending === r) {
        state.pending = null;
        state.frame = tag.f; state.tc = tag.tc; state.shownSequence = tag.seq;
        if (!state.held) $('tc').textContent = tag.tc;
      }
      const w = state.waiting.get(r);
      if (w) {
        state.waiting.delete(r);
        for (const cb of w.cbs) { try { cb(tag); } catch (e) { /* a check's own */ } }
      }
    } else if (m.t === 'rung') {
      state.rung = { i: m.i, of: m.of, w: m.w, h: m.h, hdr: !!m.hdr };
      status();
    } else if (m.t === 'hello') {
      state.fps = m.fps; state.sequence = m.sequence; state.color = m.color || state.color; state.codec = m.codec || '';
      state.sentHdr = !!m.hdr;
      told();  // (whether this page follows, for Montage's list of viewers)
    } else if (m.t === 'follow') {
      // (Montage brings this page back to the live picture; a note being written stays as it is, on its frame)
      state.broughtBack++;
      live();
    } else if (m.t === 'ack' || m.t === 'err') {
      const n = state.notes.get(m.id);
      if (n) { n.status = m.t === 'ack' ? 'sent' : ('not sent: ' + (m.why || '')); n.el.querySelector('.sent').textContent = m.t === 'ack' ? '✓' : n.status; }
    } else if (m.t === 'p') {
      pointer(m);
    } else if (m.t === 'end') {
      // (the link's time is up: Montage lets this connection go)
      state.stage = 'expired'; state.error = m.why || '';
      if (state.pc) state.pc.close();
      status();
    }
  }

  // Which frame is on screen: the picture's RTP timestamp names it (else that of the picture the receiver last played
  // out, else, where the browser says neither, the newest frame told of a frame's time ago).
  function shown(meta) {
    if (meta && meta.rtpTimestamp !== undefined) { state.timing = 'frame'; return state.tags.get(meta.rtpTimestamp >>> 0); }
    const pc = state.pc, rx = pc && pc.getReceivers ? pc.getReceivers().find((x) => x.track && x.track.kind === 'video') : null;
    const sources = rx && rx.getSynchronizationSources ? rx.getSynchronizationSources() : [];
    if (sources.length && sources[0].rtpTimestamp !== undefined) {
      const t = state.tags.get(sources[0].rtpTimestamp >>> 0);
      if (t) { state.timing = 'source'; return t; }
    }
    state.timing = 'guess';
    const now = performance.now(), wait = 1000 * state.fps[1] / state.fps[0];
    for (let i = state.tagOrder.length - 1; i >= 0; --i) {
      const t = state.tags.get(state.tagOrder[i]);
      if (t && now - t.at >= wait) return t;
    }
    return undefined;
  }

  function watchFrames() {
    if (state.watching) return;  // (once, whichever connection plays into the video)
    state.watching = true;
    const v = $('video');
    const step = (now, meta) => {
      state.presented++;
      const t = shown(meta);
      const rtp = meta && meta.rtpTimestamp !== undefined ? meta.rtpTimestamp >>> 0 : null;
      state.pending = null;
      if (t) {
        state.frame = t.f; state.tc = t.tc; state.shownSequence = t.seq; state.rtp = meta ? meta.rtpTimestamp : null;
        if (!state.held) $('tc').textContent = t.tc;
      } else if (rtp !== null) {
        state.pending = rtp;  // (its tag not here yet: the frame shown is named when it comes)
      }
      keep(v, t, rtp);
      for (const [r, w] of state.waiting) if (now - w.at > 1000) state.waiting.delete(r);
      // A check given a picture whose tag has not come yet can wait for it: later(cb) calls cb with the tag when it
      // comes (within a second; never, if it does not).
      const later = (cb) => {
        if (t || rtp === null) return;
        const w = state.waiting.get(rtp) || { at: now, cbs: [] };
        w.cbs.push(cb);
        state.waiting.set(rtp, w);
      };
      for (const f of state.onFrame) { try { f(now, meta, v, t, later); } catch (e) { /* a check's own */ } }
      if (v.requestVideoFrameCallback) v.requestVideoFrameCallback(step);
    };
    if (v.requestVideoFrameCallback) v.requestVideoFrameCallback(step);
    else setInterval(() => step(performance.now(), undefined), 40);
    v.addEventListener('resize', layout);
    window.addEventListener('resize', layout);
    layout();
  }

  // ---- Following the live picture, or holding a frame ----

  // The last two seconds shown (as many frames as two seconds of the sequence's, at most 60), each frame once, at up
  // to 640 pixels wide: what a reviewer can step back through once they hold. Kept only while the picture is on
  // screen and followed.
  const spare = [];
  function keep(v, t, rtp) {
    if (state.held || state.away || $('review').hidden || !v.videoWidth) return;
    const f = t ? t.f : (rtp !== null ? -1 : null);
    if (f === null) return;
    choose(v);
    const h = state.history, last = h[h.length - 1];
    let e = last && f >= 0 && last.tag && last.tag.f === f && last.tag.seq === t.seq ? last : null;
    if (!e) {
      const most = Math.max(2, Math.min(60, Math.round(2 * state.fps[0] / state.fps[1])));
      while (h.length >= most) spare.push(h.shift().c);
      e = { tag: t || null, rtp, c: spare.pop() || picture() };
      h.push(e);
    }
    const s = Math.min(1, 640 / v.videoWidth);
    grab(e.c, v, Math.max(2, Math.round(v.videoWidth * s)), Math.max(2, Math.round(v.videoHeight * s)));
  }
  // How a picture is copied off the video: drawn from it onto a plain canvas, or onto one kept for reading, or through
  // a VideoFrame made of it, or through WebGL (a texture of it drawn). Browsers differ: one has copied nothing from a WebRTC video onto a plain canvas and only
  // black onto one kept for reading. Each way is tried on the pictures shown (onto a small canvas of its own) until
  // one copies a picture with something in it, neither nothing nor one colour all over, and that one is kept to. Until
  // then the first that draws at all is used (a picture may be one colour: black before the programme begins), its
  // frames let go once a way is found.
  const copies = ['canvas', 'readable', 'frame', 'gl'];
  state.capture = { how: copies[0], proven: false, looks: {} };
  function picture(how = state.capture.how) {
    const c = document.createElement('canvas');
    c.how = how;
    // (a plain canvas for the first way only: the others' pictures are kept on canvases kept for reading, where the
    // browser whose plain canvases took nothing from its video drew them)
    c.g = c.getContext('2d', how === 'canvas' ? undefined : { willReadFrequently: true });
    return c;
  }
  // Draws the video's picture onto the context `g` at w x h the way `how` (throwing what stopped it); drawVideo, the
  // same, false when nothing could be drawn.
  function copyVideo(g, v, w, h, how) {
    if (how === 'frame') {
      if (typeof VideoFrame !== 'function') throw new Error('no VideoFrame');
      const f = new VideoFrame(v);
      try { g.drawImage(f, 0, 0, w, h); } finally { f.close(); }
    } else if (how === 'gl') {
      const c = textured(v, w, h);
      if (!c) throw new Error('no WebGL');
      g.drawImage(c, 0, 0, w, h);
    } else {
      g.drawImage(v, 0, 0, w, h);
    }
  }
  function drawVideo(g, v, w, h, how = state.capture.how) {
    try { copyVideo(g, v, w, h, how); return true; } catch (e) { return false; }  // (no picture yet)
  }
  state.draw = drawVideo;
  // The video's picture drawn through WebGL at w x h, on a WebGL canvas of its own (null where there is no WebGL).
  let gl;
  function textured(v, w, h) {
    if (gl === undefined) {
      gl = null;
      const c = document.createElement('canvas'), x = c.getContext('webgl', { preserveDrawingBuffer: true });
      if (!x) return null;
      const shader = (type, text) => { const s = x.createShader(type); x.shaderSource(s, text); x.compileShader(s); return s; };
      const p = x.createProgram();
      x.attachShader(p, shader(x.VERTEX_SHADER,
        'attribute vec2 p; varying vec2 u; void main() { u = vec2(0.5 + 0.5 * p.x, 0.5 - 0.5 * p.y); gl_Position = vec4(p, 0.0, 1.0); }'));
      x.attachShader(p, shader(x.FRAGMENT_SHADER,
        'precision highp float; varying vec2 u; uniform sampler2D t; void main() { gl_FragColor = texture2D(t, u); }'));
      x.linkProgram(p);
      if (!x.getProgramParameter(p, x.LINK_STATUS)) return null;
      x.useProgram(p);
      x.bindBuffer(x.ARRAY_BUFFER, x.createBuffer());
      x.bufferData(x.ARRAY_BUFFER, new Float32Array([-1, -1, 1, -1, -1, 1, 1, 1]), x.STATIC_DRAW);
      const a = x.getAttribLocation(p, 'p');
      x.enableVertexAttribArray(a);
      x.vertexAttribPointer(a, 2, x.FLOAT, false, 0, 0);
      x.bindTexture(x.TEXTURE_2D, x.createTexture());
      x.texParameteri(x.TEXTURE_2D, x.TEXTURE_MIN_FILTER, x.LINEAR);
      x.texParameteri(x.TEXTURE_2D, x.TEXTURE_MAG_FILTER, x.LINEAR);
      x.texParameteri(x.TEXTURE_2D, x.TEXTURE_WRAP_S, x.CLAMP_TO_EDGE);
      x.texParameteri(x.TEXTURE_2D, x.TEXTURE_WRAP_T, x.CLAMP_TO_EDGE);
      gl = { c, x };
    }
    if (!gl) return null;
    const { c, x } = gl;
    if (c.width !== w || c.height !== h) { c.width = w; c.height = h; }
    x.viewport(0, 0, w, h);
    x.texImage2D(x.TEXTURE_2D, 0, x.RGBA, x.RGBA, x.UNSIGNED_BYTE, v);
    x.drawArrays(x.TRIANGLE_STRIP, 0, 4);
    return c;
  }
  // Whether a copy has anything drawn, and how far apart its lightest and darkest are (over 5 x 5 points across it).
  function look(c) {
    const px = c.g.getImageData(0, 0, c.width, c.height).data;
    let drawn = false, lo = 1, hi = 0;
    for (let j = 1; j <= 5; ++j) for (let i = 1; i <= 5; ++i) {
      const k = (Math.floor(j * c.height / 6) * c.width + Math.floor(i * c.width / 6)) * 4;
      if (px[k + 3] > 0) drawn = true;
      const l = (0.2126 * px[k] + 0.7152 * px[k + 1] + 0.0722 * px[k + 2]) / 255;
      lo = Math.min(lo, l); hi = Math.max(hi, l);
    }
    return { drawn, spread: drawn ? Math.round(1000 * (hi - lo)) / 1000 : 0 };
  }
  const probes = {};
  function choose(v) {
    const k = state.capture;
    if (k.proven) return;
    const w = 48, h = Math.max(2, Math.round(48 * v.videoHeight / v.videoWidth));
    let first = null;
    for (const how of copies) {
      const c = probes[how] || (probes[how] = picture(how));
      if (c.width !== w || c.height !== h) { c.width = w; c.height = h; } else c.g.clearRect(0, 0, w, h);
      // (what each way gave, or what stopped it: the drawing, else the reading back)
      let l;
      try { copyVideo(c.g, v, w, h, how); } catch (e) { l = { drawn: false, drawing: String(e) }; }
      if (!l) try { l = look(c); } catch (e) { l = { drawn: false, reading: String(e) }; }
      l.size = [v.videoWidth, v.videoHeight];
      k.looks[how] = l;
      if (!l.drawn) continue;
      if (l.spread > 0.02) { use(how); k.proven = true; return; }
      if (first === null) first = how;
    }
    if (first !== null) use(first);
  }
  function use(how) {
    if (state.capture.how === how) return;
    state.capture.how = how;
    state.history.length = 0; spare.length = 0;
  }
  // Copies the video's picture onto `c` at w x h (the way chosen).
  function grab(c, v, w, h) {
    if (c.how !== state.capture.how) return;  // (a canvas of a way given up)
    if (c.width !== w || c.height !== h) { c.width = w; c.height = h; }
    drawVideo(c.g, v, w, h, c.how);
  }
  // (a kept frame's tag, which may have come after it)
  const tagOf = (e) => e.tag || (e.rtp !== null ? state.tags.get(e.rtp) : undefined);

  // Holds the frame shown (or `back` frames before it, as far as the frames kept go): the picture stops on it and
  // Montage is told this page no longer follows. True when there is a frame to hold.
  function hold(back = 0) {
    const v = $('video');
    if (!state.held) {
      // (the frame on screen now, at its full size, newest of those to step through)
      const now = state.frame >= 0 ? { f: state.frame, tc: state.tc, seq: state.shownSequence || state.sequence } : null;
      if (!now) return false;
      const c = picture();
      if (v.videoWidth) grab(c, v, v.videoWidth, v.videoHeight);
      // (each frame once: a picture kept before its tag came may name the frame of the one after it)
      const list = [];
      for (const e of state.history) {
        const t = tagOf(e);
        if (t && t.f !== now.f && (!list.length || list[list.length - 1].tag.f !== t.f)) list.push({ tag: t, c: e.c });
      }
      list.push({ tag: { f: now.f, tc: now.tc, seq: now.seq }, c });
      state.held = { list, i: list.length - 1 };
      state.following = false;
    }
    step(-back);
    return true;
  }
  // Steps the frame held by `n` (back, negative; on, positive). Stepping on past the newest follows the live picture
  // again.
  function step(n) {
    if (!state.held) { if (n < 0) hold(-n - 1); return; }
    const h = state.held, i = h.i + n;
    if (i >= h.list.length) { live(); return; }
    h.i = Math.max(0, i);
    const e = h.list[h.i];
    state.heldFrame = e.tag.f;
    shownHeld();
    told();
  }
  function shownHeld() {
    const h = state.held, held = $('held');
    $('live').hidden = !h; $('hold').hidden = !!h;
    held.hidden = $('heldTag').hidden = !h;
    if (!h) { $('tc').textContent = state.tc || '--:--:--:--'; status(); return; }
    const e = h.list[h.i];
    if (held.width !== e.c.width || held.height !== e.c.height) { held.width = e.c.width; held.height = e.c.height; }
    // (a canvas kept for reading too, like the copies: a browser has drawn nothing from its video onto a plain canvas,
    // and shown nothing of the frame held on one)
    held.getContext('2d', { willReadFrequently: true }).drawImage(e.c, 0, 0);
    $('tc').textContent = e.tag.tc;
    $('heldTag').textContent = 'Held: ' + e.tag.tc + (h.i < h.list.length - 1 ? ' (' + (h.i - h.list.length + 1) + ')' : '');
    state.held.tc = e.tag.tc;
    status();
  }
  // Follows the live picture again (what is being written stays as it is).
  function live() {
    state.held = null; state.heldFrame = undefined; state.following = true;
    shownHeld();
    told();
  }
  state.hold = hold; state.step = step; state.live = live;
  // The frame looked at: the one held, else the one shown.
  function here() {
    if (state.held) { const t = state.held.list[state.held.i].tag; return { f: t.f, tc: t.tc, seq: t.seq || state.sequence }; }
    if (state.frame < 0) return null;
    return { f: state.frame, tc: state.tc, seq: state.shownSequence || state.sequence };
  }
  state.here = here;
  // Montage is told whether this page follows, the frame held and why not.
  function told() {
    const dc = state.dc;
    if (!dc || dc.readyState !== 'open') return;
    const held = state.held ? state.held.list[state.held.i].tag : null;
    const m = { t: 'follow', on: !held && !state.away, f: held ? held.f : -1, tc: held ? held.tc : '', why: held ? 'held' : state.away ? state.away : '' };
    const json = JSON.stringify(m);
    if (json === state.lastTold) return;
    state.lastTold = json;
    try { dc.send(json); } catch (e) { /* closing */ }
  }
  // Away: the page hidden (another tab, the phone locked) or the picture scrolled almost out of view.
  let stageSeen = true;
  function away() {
    const was = state.away;
    state.away = document.hidden ? 'hidden' : (!$('review').hidden && !stageSeen ? 'scrolled' : false);
    if (state.away !== was) { told(); status(); }
  }
  document.addEventListener('visibilitychange', away);
  if (window.IntersectionObserver) {
    // (only once the review is shown: before, the stage is not laid out at all)
    new IntersectionObserver((seen) => {
      if ($('review').hidden) return;
      for (const e of seen) stageSeen = e.intersectionRatio >= 0.25;
      away();
    }, { threshold: [0, 0.25, 0.5, 1] }).observe($('stage'));
  }

  // ---- Notes ----

  // A note on the frame it was begun on (the draft's), else on the frame looked at now.
  function note(text, strokes) {
    if (!state.dc || state.dc.readyState !== 'open') return null;
    const at = state.draft || here();
    if (!at) return null;
    const id = newId();
    const drawing = strokes || state.strokes;
    const json = JSON.stringify({ t: 'note', id, f: at.f, tc: at.tc, seq: at.seq, text, drawing });
    // (what Montage takes in one message; the channel's own limit is about the same)
    if (json.length > 240000) { state.error = 'That drawing is too detailed to send: clear it and draw it again more simply'; $('noteError').textContent = state.error; return null; }
    try { state.dc.send(json); } catch (err) { state.error = err.message; $('noteError').textContent = err.message; return null; }
    $('noteError').textContent = '';
    const li = document.createElement('li');
    const tc = document.createElement('span'); tc.className = 'tc'; tc.textContent = at.tc;
    const body = document.createElement('span'); body.textContent = text || (drawing.length ? '(a drawing)' : '');
    const sent = document.createElement('span'); sent.className = 'sent'; sent.textContent = '…';
    li.append(tc, body, sent);
    $('notes').prepend(li);
    state.notes.set(id, { text, frame: at.f, status: 'sending', el: li });
    state.strokes = [];
    unpin();
    paint();
    return id;
  }
  state.note = note;

  // A note begun (its first words typed, or its drawing begun) is fixed to the frame looked at then, whatever the
  // live picture does while it is written; "This frame" moves it to the frame looked at now.
  function pin(again) {
    if (state.draft && !again) return;
    const at = here();
    if (!at) return;
    state.draft = at;
    $('noteAt').hidden = false;
    $('noteAt').querySelector('b').textContent = at.tc;
  }
  function unpin() { state.draft = null; $('noteAt').hidden = true; }
  state.pin = pin;

  // ---- Drawing and pointing, in 0..1 of the picture ----

  let drawing = false, pointing = false, stroke = null, lastPointer = 0;
  const ink = $('ink');
  function box() {
    const v = $('video'), r = v.getBoundingClientRect();
    const vw = v.videoWidth || 16, vh = v.videoHeight || 9, s = Math.min(r.width / vw, r.height / vh);
    const w = vw * s, h = vh * s;
    return { x: (r.width - w) / 2, y: (r.height - h) / 2, w, h };
  }
  function layout() {
    const b = box();
    Object.assign(ink.style, { left: b.x + 'px', top: b.y + 'px', width: b.w + 'px', height: b.h + 'px' });
    ink.width = Math.round(b.w * devicePixelRatio); ink.height = Math.round(b.h * devicePixelRatio);
    const p = $('pointers').style;
    Object.assign(p, { left: b.x + 'px', top: b.y + 'px', width: b.w + 'px', height: b.h + 'px', inset: 'auto' });
    Object.assign($('held').style, { left: b.x + 'px', top: b.y + 'px', width: b.w + 'px', height: b.h + 'px' });
    paint();
  }
  function paint() {
    const g = ink.getContext('2d');
    g.clearRect(0, 0, ink.width, ink.height);
    for (const s of state.strokes.concat(stroke ? [stroke] : [])) {
      g.strokeStyle = s.color; g.lineWidth = s.width * ink.width; g.lineCap = g.lineJoin = 'round';
      g.beginPath();
      s.points.forEach(([x, y], i) => (i ? g.lineTo : g.moveTo).call(g, x * ink.width, y * ink.height));
      g.stroke();
    }
  }
  const at = (e) => {
    const r = ink.getBoundingClientRect();
    return [Math.min(1, Math.max(0, (e.clientX - r.left) / r.width)), Math.min(1, Math.max(0, (e.clientY - r.top) / r.height))];
  };
  let scrub = null;  // (a drag across the picture, not drawing: stepping through the frames, a frame each 24 px)
  ink.addEventListener('pointerdown', (e) => {
    if (!drawing) {
      if (!pointing) { scrub = { x: e.clientX, id: e.pointerId }; try { ink.setPointerCapture(e.pointerId); } catch (err) { /* gone */ } }
      return;
    }
    ink.setPointerCapture(e.pointerId);
    pin();
    stroke = { tool: 'pen', color: state.color, width: 0.005, points: [at(e)] };
  });
  ink.addEventListener('pointermove', (e) => {
    if (scrub && scrub.id === e.pointerId) {
      const n = Math.trunc((e.clientX - scrub.x) / 24);
      if (n) { scrub.x += n * 24; step(n); }
    }
    if (stroke && stroke.points.length < 4000) { stroke.points.push(at(e).map((v) => Math.round(v * 1e4) / 1e4)); paint(); }
    if (pointing && state.dc && state.dc.readyState === 'open' && performance.now() - lastPointer > 50) {
      lastPointer = performance.now();
      const [x, y] = at(e);
      state.dc.send(JSON.stringify({ t: 'p', x, y }));
    }
  });
  const endStroke = () => { scrub = null; if (stroke && stroke.points.length > 1 && state.strokes.length < 200) state.strokes.push(stroke); stroke = null; paint(); };
  ink.addEventListener('pointerup', endStroke);
  ink.addEventListener('pointercancel', endStroke);
  ink.addEventListener('pointerleave', () => { if (pointing && state.dc && state.dc.readyState === 'open') state.dc.send(JSON.stringify({ t: 'p', off: true })); });

  const others = new Map();
  function pointer(m) {
    let el = others.get(m.id);
    if (m.off) { if (el) { el.remove(); others.delete(m.id); } return; }
    if (!el) {
      el = document.createElement('div'); el.className = 'pointer';
      el.append(document.createElement('span'));
      $('pointers').append(el); others.set(m.id, el);
    }
    el.style.left = (m.x * 100) + '%'; el.style.top = (m.y * 100) + '%';
    el.style.background = /^#[0-9a-f]{6}$/i.test(m.c || '') ? m.c : '#ffffff';
    el.firstChild.textContent = m.who || '';
    clearTimeout(el.gone);
    el.gone = setTimeout(() => { el.remove(); others.delete(m.id); }, 4000);
  }

  // ---- The page ----

  try { $('author').value = localStorage.getItem('montage.review.author') || ''; } catch (e) { /* storage off */ }
  $('join').addEventListener('submit', async (e) => {
    e.preventDefault();
    const author = $('author').value.trim(), pass = $('pass').value;
    try { localStorage.setItem('montage.review.author', author); } catch (err) { /* storage off */ }
    $('joinError').textContent = '';
    const button = $('join').querySelector('button');
    if (button.disabled) return;
    button.disabled = true;
    try {
      await join(author, pass);
      $('join').hidden = true; $('review').hidden = false;
      layout();
      away();
    } catch (err) {
      state.error = err.message; $('joinError').textContent = err.message;
    } finally {
      button.disabled = false;
    }
  });
  $('note').addEventListener('input', () => {
    if ($('note').value.trim()) pin();
    else if (!state.strokes.length && !stroke) unpin();
  });
  $('repin').addEventListener('click', () => pin(true));
  $('hold').addEventListener('click', () => hold());
  $('live').addEventListener('click', () => live());
  // Scrolling over the picture steps through the frames kept (back, up or left; on, down or right).
  $('stage').addEventListener('wheel', (e) => {
    const d = Math.abs(e.deltaX) > Math.abs(e.deltaY) ? e.deltaX : e.deltaY;
    if (!d) return;
    e.preventDefault();
    step(d < 0 ? -1 : 1);
  }, { passive: false });
  document.addEventListener('keydown', (e) => {
    if ($('review').hidden || e.target.closest('input, textarea') || e.altKey || e.ctrlKey || e.metaKey) return;
    if (e.key === 'ArrowLeft') { e.preventDefault(); step(-1); }
    else if (e.key === 'ArrowRight') { e.preventDefault(); step(1); }
    else if (e.key === 'Escape' && state.held) live();
  });
  $('noteForm').addEventListener('submit', (e) => {
    e.preventDefault();
    const text = $('note').value.trim();
    if (!text && !state.strokes.length) return;
    if (note(text)) $('note').value = '';
  });
  $('sound').addEventListener('click', () => { const v = $('video'); v.muted = !v.muted; $('sound').textContent = v.muted ? 'Sound on' : 'Sound off'; });
  $('draw').addEventListener('click', () => { drawing = !drawing; $('draw').classList.toggle('on', drawing); ink.style.cursor = drawing ? 'crosshair' : ''; });
  $('clear').addEventListener('click', () => { state.strokes = []; if (!$('note').value.trim()) unpin(); paint(); });
  $('point').addEventListener('click', () => { pointing = !pointing; $('point').classList.toggle('on', pointing); });
  // (a phone that has no full screen for the page's own elements shows the video alone full screen)
  $('full').hidden = !$('stage').requestFullscreen && !$('video').webkitEnterFullscreen;
  $('full').addEventListener('click', () => {
    const s = $('stage'), v = $('video');
    if (!s.requestFullscreen) { if (v.webkitEnterFullscreen) v.webkitEnterFullscreen(); return; }
    (document.fullscreenElement ? document.exitFullscreen() : s.requestFullscreen()).catch(() => {});
  });
  // Left (the tab closed, another page opened): Montage is told at once, by the session's end and by the connection
  // closing (its channel closes with it), whichever gets there while the page still can.
  window.addEventListener('pagehide', () => {
    if (state.session) fetch(state.session, { method: 'DELETE', headers: { Authorization: 'Bearer ' + state.pass }, keepalive: true }).catch(() => {});
    if (state.pc) { try { state.pc.close(); } catch (e) { /* closed */ } }
  });
})();
)js";
}

}  // namespace montage::output
