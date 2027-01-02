// Simple mode canvas player: pooled <video>/<audio> elements, fit/fill, looks, speed, fades, dissolves, and engine titles.
import { withLookFilter } from './looks.js';

const FADE_SEC = 1.0;

function dbToGain(db) {
    if (!Number.isFinite(db)) return 1;
    if (db <= -48) return 0;
    return Math.min(1, Math.pow(10, db / 20));
}

function drawFitted(ctx, source, sw, sh, dw, dh, fill, alpha = 1) {
    if (!source || sw <= 0 || sh <= 0 || alpha <= 0) return;
    ctx.save();
    ctx.globalAlpha = Math.max(0, Math.min(1, alpha));
    const scale = fill ? Math.max(dw / sw, dh / sh) : Math.min(dw / sw, dh / sh);
    const rw = sw * scale;
    const rh = sh * scale;
    const dx = (dw - rw) / 2;
    const dy = (dh - rh) / 2;
    ctx.drawImage(source, dx, dy, rw, rh);
    ctx.restore();
}

export class Player {
    constructor(canvas, { engine = null, onTime = null } = {}) {
        this.canvas = canvas;
        this.ctx = canvas.getContext('2d');
        this.engine = engine;
        this.onTime = onTime;

        this.seq = null;
        this.mediaByPath = new Map();
        this.urls = new Map();
        this.videoPool = new Map();
        this.audioPool = new Map();
        this.stillCache = new Map();
        this.titleCache = new Map();
        this.titleInFlight = new Set();

        this._time = 0;
        this._playing = false;
        this._raf = 0;
        this._lastPerf = 0;
        this._lastSyncDelta = 0;
        this._activeAudioEl = null;
    }

    get currentTime() {
        return this._time;
    }

    get playing() {
        return this._playing;
    }

    duration() {
        if (!this.seq || !(this.seq.fps > 0)) return 0;
        return (this.seq.frames || 0) / this.seq.fps;
    }

    syncDelta() {
        return this._lastSyncDelta;
    }

    _urlFor(p) {
        if (this.urls.has(p)) return this.urls.get(p);
        const file = this.mediaByPath.get(p);
        if (!file) return null;
        const url = URL.createObjectURL(file);
        this.urls.set(p, url);
        return url;
    }

    _isImage(p) {
        const file = this.mediaByPath.get(p);
        if (file && file.type && file.type.startsWith('image/')) return true;
        return /\.(jpe?g|png|webp|gif|bmp)$/i.test(p || '');
    }

    _ensureVideo(p) {
        if (this.videoPool.has(p)) return this.videoPool.get(p);
        const url = this._urlFor(p);
        if (!url) return null;
        const el = document.createElement('video');
        el.src = url;
        el.preload = 'auto';
        el.playsInline = true;
        el.crossOrigin = 'anonymous';
        const redrawPaused = () => {
            if (!this._playing) this._drawAt(this._time);
        };
        el.addEventListener('loadedmetadata', () => {
            if (!this._playing) {
                this._syncMedia(this._time, true);
                this._drawAt(this._time);
            }
        });
        el.addEventListener('loadeddata', redrawPaused);
        el.addEventListener('canplay', redrawPaused);
        el.addEventListener('seeked', redrawPaused);
        el.load();
        this.videoPool.set(p, el);
        return el;
    }

    _ensureAudio(p) {
        if (this.audioPool.has(p)) return this.audioPool.get(p);
        const url = this._urlFor(p);
        if (!url) return null;
        const el = document.createElement('audio');
        el.src = url;
        el.preload = 'auto';
        el.load();
        this.audioPool.set(p, el);
        return el;
    }

    _ensureStill(p) {
        if (this.stillCache.has(p)) return this.stillCache.get(p);
        const file = this.mediaByPath.get(p);
        if (!file) return null;
        this.stillCache.set(p, null);
        createImageBitmap(file).then((bmp) => {
            this.stillCache.set(p, bmp);
            if (!this._playing) this._drawAt(this._time);
        }).catch(() => {});
        return null;
    }

    _cacheTitleCanvas(key, canvas) {
        if (this.titleCache.size >= 96 && !this.titleCache.has(key)) {
            const oldest = this.titleCache.keys().next().value;
            if (oldest !== undefined) this.titleCache.delete(oldest);
        }
        this.titleCache.set(key, canvas);
    }

    _isTitleAnimatedAt(clip, localSec) {
        if (!clip || localSec === null || localSec === undefined) return false;
        const fps = this.seq?.fps || 30;
        const durSec = fps > 0 ? (clip.frames || 0) / fps : 0;
        if (clip.kinetic) return true;
        if ((clip.animInSec || 0) > 0 && localSec < clip.animInSec) return true;
        if ((clip.animOutSec || 0) > 0 && durSec > 0 && localSec > durSec - clip.animOutSec) return true;
        return false;
    }

    _requestTitleFrame(clip, key, w, h, frame = -1) {
        if (this.titleCache.has(key)) return this.titleCache.get(key);
        if (!this.engine || this.titleInFlight.has(key)) return null;
        this.titleInFlight.add(key);
        const call = frame < 0
            ? this.engine.call('titleImage', clip.id, w, h)
            : this.engine.call('titleImageAt', clip.id, w, h, frame);
        call.then((rgba) => {
            this.titleInFlight.delete(key);
            if (!rgba || rgba.length !== w * h * 4) return;
            const c = document.createElement('canvas');
            c.width = w;
            c.height = h;
            const ctx = c.getContext('2d');
            const imgData = new ImageData(new Uint8ClampedArray(rgba.buffer, rgba.byteOffset, rgba.byteLength), w, h);
            ctx.putImageData(imgData, 0, 0);
            this._cacheTitleCanvas(key, c);
            if (!this._playing) this._drawAt(this._time);
        }).catch(() => {
            this.titleInFlight.delete(key);
        });
        return null;
    }

    _ensureTitle(clip, localSec = null) {
        const w = this.canvas.width;
        const h = this.canvas.height;
        const fps = this.seq?.fps || 30;
        const holdKey = `${clip.id}:${w}x${h}:${clip.text || ''}:hold`;
        if (this._isTitleAnimatedAt(clip, localSec)) {
            const qFrame = Math.max(0, Math.min(Math.max(0, (clip.frames || 1) - 1), Math.round((Math.floor(Math.max(0, localSec) * 12) / 12) * fps)));
            const animKey = `${clip.id}:${w}x${h}:${clip.text || ''}:f${qFrame}`;
            const hit = this._requestTitleFrame(clip, animKey, w, h, qFrame);
            if (hit) return { canvas: hit, animated: true };
            const hold = this._requestTitleFrame(clip, holdKey, w, h, -1);
            return hold ? { canvas: hold, animated: false } : null;
        }
        const hold = this._requestTitleFrame(clip, holdKey, w, h, -1);
        return hold ? { canvas: hold, animated: false } : null;
    }

    _prewarmTitle(clip) {
        if (!this.engine || !clip) return;
        const w = this.canvas.width;
        const h = this.canvas.height;
        const fps = this.seq?.fps || 30;
        const durSec = fps > 0 ? (clip.frames || 0) / fps : 0;
        this._requestTitleFrame(clip, `${clip.id}:${w}x${h}:${clip.text || ''}:hold`, w, h, -1);
        if (!clip.kinetic && !(clip.animInSec > 0) && !(clip.animOutSec > 0)) return;
        const steps = new Set();
        if (clip.kinetic || (clip.animInSec || 0) > 0) {
            const inEnd = clip.kinetic ? Math.min(durSec, Math.max(clip.animInSec || 1.2, 1.2)) : Math.min(durSec, clip.animInSec);
            for (let t = 0; t <= inEnd; t += 1 / 12) {
                steps.add(Math.max(0, Math.min(Math.max(0, (clip.frames || 1) - 1), Math.round((Math.floor(t * 12) / 12) * fps))));
            }
        }
        if ((clip.animOutSec || 0) > 0 && durSec > 0) {
            const outStart = Math.max(0, durSec - clip.animOutSec);
            for (let t = outStart; t <= durSec; t += 1 / 12) {
                steps.add(Math.max(0, Math.min(Math.max(0, (clip.frames || 1) - 1), Math.round((Math.floor(t * 12) / 12) * fps))));
            }
        }
        for (const f of Array.from(steps).slice(0, 28)) {
            this._requestTitleFrame(clip, `${clip.id}:${w}x${h}:${clip.text || ''}:f${f}`, w, h, f);
        }
    }

    load(sequence, mediaByPath) {
        if (mediaByPath) this.mediaByPath = mediaByPath;
        this.seq = sequence;

        if (sequence && sequence.width > 0 && sequence.height > 0) {
            const maxDim = 960;
            const scale = Math.min(1, maxDim / Math.max(sequence.width, sequence.height));
            const cw = Math.max(2, Math.round(sequence.width * scale));
            const ch = Math.max(2, Math.round(sequence.height * scale));
            if (this.canvas.width !== cw || this.canvas.height !== ch) {
                this.canvas.width = cw;
                this.canvas.height = ch;
            }
        }

        const dur = this.duration();
        if (this._time > dur) this._time = dur;

        if (sequence?.rows) {
            for (const c of sequence.rows.story || []) {
                if (!c.path) continue;
                if (this._isImage(c.path)) this._ensureStill(c.path);
                else this._ensureVideo(c.path);
            }
            for (const c of sequence.rows.music || []) {
                if (c.path) this._ensureAudio(c.path);
            }
            for (const c of sequence.rows.voice || []) {
                if (c.path) this._ensureAudio(c.path);
            }
            for (const c of sequence.rows.titles || []) {
                this._prewarmTitle(c);
            }
        }

        this._syncMedia(this._time, true);
        this._drawAt(this._time);
        this.onTime?.(this._time);
    }

    play() {
        if (this._playing) return;
        const dur = this.duration();
        if (dur > 0 && this._time >= dur - 0.02) this._time = 0;
        this._playing = true;
        this._lastPerf = performance.now();
        this._tick();
    }

    pause() {
        this._playing = false;
        if (this._raf) {
            cancelAnimationFrame(this._raf);
            this._raf = 0;
        }
        for (const el of this.videoPool.values()) el.pause();
        for (const el of this.audioPool.values()) el.pause();
        this._activeAudioEl = null;
    }

    seek(seconds) {
        const dur = this.duration();
        this._time = Math.max(0, Math.min(dur > 0 ? dur : Math.max(0, seconds), seconds));
        this._syncMedia(this._time, true);
        this._drawAt(this._time);
        this.onTime?.(this._time);
    }

    _activeStoryAt(t) {
        const fps = this.seq?.fps || 30;
        const list = this.seq?.rows?.story || [];
        const hits = [];
        for (let i = 0; i < list.length; i++) {
            const c = list[i];
            const start = c.start / fps;
            const end = (c.start + c.frames) / fps;
            if (t >= start && t < end) {
                hits.push({ clip: c, index: i, start, end });
            }
        }
        return hits;
    }

    _clipSourceTime(clip, t) {
        const fps = this.seq?.fps || 30;
        const speed = clip.speed || 1;
        return (clip.in / fps) + (t - clip.start / fps) * speed;
    }

    _syncAudioRow(rowClips, t, activeSet) {
        const fps = this.seq?.fps || 30;
        for (const c of rowClips || []) {
            if (!c.path) continue;
            const start = c.start / fps;
            const end = (c.start + c.frames) / fps;
            if (t < start || t >= end) continue;
            const el = this._ensureAudio(c.path);
            if (!el) continue;
            activeSet.add(el);
            const srcT = this._clipSourceTime(c, t);
            el.volume = dbToGain(c.volumeDb || 0);
            el.playbackRate = c.speed || 1;
            if (Math.abs(el.currentTime - srcT) > 0.03) {
                try { el.currentTime = srcT; } catch {}
            }
            if (this._playing && el.paused) el.play().catch(() => {});
        }
    }

    _syncMedia(t, forceSeek = false) {
        const activeVideos = new Set();
        const activeAudios = new Set();
        const hits = this._activeStoryAt(t);
        this._activeAudioEl = null;

        for (const h of hits) {
            const c = h.clip;
            if (!c.path || this._isImage(c.path)) continue;
            const el = this._ensureVideo(c.path);
            if (!el) continue;
            activeVideos.add(el);
            const srcT = this._clipSourceTime(c, t);
            const speed = c.speed || 1;
            el.playbackRate = speed;

            let vol = dbToGain(c.volumeDb || 0);
            if (c.fadeIn && t - h.start < FADE_SEC) vol *= Math.max(0, (t - h.start) / FADE_SEC);
            if (c.fadeOut && h.end - t < FADE_SEC) vol *= Math.max(0, (h.end - t) / FADE_SEC);
            el.volume = Math.max(0, Math.min(1, vol));
            el.muted = false;

            const drift = Math.abs(el.currentTime - srcT);
            if (forceSeek || drift > 0.03) {
                try { el.currentTime = Math.max(0, srcT); } catch {}
            }
            this._lastSyncDelta = el.currentTime - srcT;
            if (this._playing && el.paused) el.play().catch(() => {});
            if (!this._activeAudioEl && el.readyState >= 2) this._activeAudioEl = { el, clip: c };
        }

        this._syncAudioRow(this.seq?.rows?.music, t, activeAudios);
        this._syncAudioRow(this.seq?.rows?.voice, t, activeAudios);

        for (const el of this.videoPool.values()) {
            if (!activeVideos.has(el) && !el.paused) el.pause();
        }
        for (const el of this.audioPool.values()) {
            if (!activeAudios.has(el) && !el.paused) el.pause();
        }
    }

    _drawAt(t) {
        const ctx = this.ctx;
        const w = this.canvas.width;
        const h = this.canvas.height;
        ctx.fillStyle = '#000';
        ctx.fillRect(0, 0, w, h);

        if (!this.seq?.rows) return;
        const fps = this.seq.fps || 30;
        const story = this.seq.rows.story || [];
        const hits = this._activeStoryAt(t);

        for (const hit of hits) {
            const c = hit.clip;
            let alpha = 1;
            if (c.fadeIn && t - hit.start < FADE_SEC) alpha *= Math.max(0, (t - hit.start) / FADE_SEC);
            if (c.fadeOut && hit.end - t < FADE_SEC) alpha *= Math.max(0, (hit.end - t) / FADE_SEC);

            if (c.path) {
                withLookFilter(ctx, c.look, () => {
                    if (this._isImage(c.path)) {
                        const bmp = this._ensureStill(c.path);
                        if (bmp) drawFitted(ctx, bmp, bmp.width, bmp.height, w, h, Boolean(c.fill), alpha);
                    } else {
                        const el = this._ensureVideo(c.path);
                        if (el && el.readyState >= 2) {
                            drawFitted(ctx, el, el.videoWidth, el.videoHeight, w, h, Boolean(c.fill), alpha);
                        }
                    }
                });
            }

            // Cross-dissolve into the next clip over the final 1 s.
            if (c.dissolveAfter && hit.index + 1 < story.length) {
                const remain = hit.end - t;
                if (remain >= 0 && remain < FADE_SEC) {
                    const next = story[hit.index + 1];
                    const mix = 1 - remain / FADE_SEC;
                    if (next.path) {
                        withLookFilter(ctx, next.look, () => {
                            if (this._isImage(next.path)) {
                                const bmp = this._ensureStill(next.path);
                                if (bmp) drawFitted(ctx, bmp, bmp.width, bmp.height, w, h, Boolean(next.fill), mix);
                            } else {
                                const el2 = this._ensureVideo(next.path);
                                if (el2 && el2.readyState >= 2) {
                                    drawFitted(ctx, el2, el2.videoWidth, el2.videoHeight, w, h, Boolean(next.fill), mix);
                                }
                            }
                        });
                    }
                }
            }
        }

        // Draw active title overlays from the engine's renderer.
        for (const tc of this.seq.rows.titles || []) {
            const start = tc.start / fps;
            const end = (tc.start + tc.frames) / fps;
            if (t < start || t >= end) continue;
            const localSec = Math.max(0, t - start);
            const entry = this._ensureTitle(tc, localSec);
            if (!entry?.canvas) continue;
            if (entry.animated) {
                ctx.drawImage(entry.canvas, 0, 0, w, h);
                continue;
            }
            let titleAlpha = 1;
            const ramp = 0.3;
            if (tc.animIn && localSec < ramp) titleAlpha *= Math.max(0, localSec / ramp);
            if (tc.animOut && end - t < ramp) titleAlpha *= Math.max(0, (end - t) / ramp);
            if (titleAlpha < 1) {
                ctx.save();
                ctx.globalAlpha = titleAlpha;
                ctx.drawImage(entry.canvas, 0, 0, w, h);
                ctx.restore();
            } else {
                ctx.drawImage(entry.canvas, 0, 0, w, h);
            }
        }
    }

    _tick() {
        if (!this._playing) return;
        const now = performance.now();
        const dt = Math.min(0.1, (now - this._lastPerf) / 1000);
        this._lastPerf = now;

        const dur = this.duration();
        // Follow active video element's clock when playing smoothly so sound stays locked within 1 frame.
        if (this._activeAudioEl && !this._activeAudioEl.el.paused && this._activeAudioEl.el.readyState >= 2) {
            const { el, clip } = this._activeAudioEl;
            const fps = this.seq?.fps || 30;
            const speed = clip.speed || 1;
            const clipStart = clip.start / fps;
            const fromEl = clipStart + (el.currentTime - clip.in / fps) / speed;
            if (Number.isFinite(fromEl) && fromEl >= this._time - 0.1 && fromEl <= dur + 0.1) {
                this._time = Math.max(0, Math.min(dur, fromEl));
            } else {
                this._time += dt;
            }
        } else {
            this._time += dt;
        }

        if (dur > 0 && this._time >= dur) {
            this._time = dur;
            this._drawAt(this._time);
            this.onTime?.(this._time);
            this.pause();
            return;
        }

        this._syncMedia(this._time, false);
        this._drawAt(this._time);
        this.onTime?.(this._time);
        this._raf = requestAnimationFrame(() => this._tick());
    }
}
