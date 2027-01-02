// One-step browser export via WebCodecs + Mediabunny muxer (MP4 H.264/AAC with WebM VP9/Opus fallback).
// Uses setTimeout(0) pacing (never requestAnimationFrame) so hidden tabs keep exporting.
import {
    ALL_FORMATS,
    BlobSource,
    BufferTarget,
    CanvasSink,
    EncodedAudioPacketSource,
    EncodedPacket,
    EncodedVideoPacketSource,
    Input,
    Mp4OutputFormat,
    Output,
    WebMOutputFormat,
} from '../vendor/mediabunny.mjs';
import { withLookFilter } from '../ui/looks.js';
import { mixSequence } from './mix.js';

const SHAPES = {
    phone: { w: 1080, h: 1920 },
    wide: { w: 1920, h: 1080 },
    square: { w: 1080, h: 1080 },
};

const FADE_SEC = 1.0;
const SAMPLE_RATE = 48000;

function makeAbortError() {
    return new DOMException('Export cancelled', 'AbortError');
}

function checkAborted(signal) {
    if (signal?.aborted) throw makeAbortError();
}

function isImage(p, mediaByPath) {
    const f = mediaByPath.get(p);
    if (f && f.type && f.type.startsWith('image/')) return true;
    return /\.(jpe?g|png|webp|gif|bmp)$/i.test(p || '');
}

function sampleReframe(points, mediaSec) {
    if (!points || points.length === 0) return { x: 0.5, y: 0.5 };
    if (points.length === 1 || mediaSec <= points[0].t) return { x: points[0].x, y: points[0].y };
    const last = points[points.length - 1];
    if (mediaSec >= last.t) return { x: last.x, y: last.y };
    for (let i = 1; i < points.length; ++i) {
        const a = points[i - 1];
        const b = points[i];
        if (mediaSec <= b.t) {
            const span = Math.max(1e-6, b.t - a.t);
            const u = (mediaSec - a.t) / span;
            return { x: a.x + (b.x - a.x) * u, y: a.y + (b.y - a.y) * u };
        }
    }
    return { x: 0.5, y: 0.5 };
}

function drawReframed(ctx, src, sw, sh, dw, dh, fill, alpha, center) {
    if (!src || sw <= 0 || sh <= 0 || alpha <= 0) return;
    ctx.save();
    ctx.globalAlpha = Math.max(0, Math.min(1, alpha));
    const scale = fill ? Math.max(dw / sw, dh / sh) : Math.min(dw / sw, dh / sh);
    const rw = sw * scale;
    const rh = sh * scale;
    let dx = (dw - rw) / 2;
    let dy = (dh - rh) / 2;
    if (fill && center) {
        dx = Math.max(dw - rw, Math.min(0, dw / 2 - center.x * rw));
        dy = Math.max(dh - rh, Math.min(0, dh / 2 - center.y * rh));
    }
    ctx.drawImage(src, dx, dy, rw, rh);
    ctx.restore();
}

async function pickEncoders(w, h, fps) {
    const mp4Candidates = [
        { webCodec: 'avc1.640028', mbCodec: 'avc' },
        { webCodec: 'avc1.4d002a', mbCodec: 'avc' },
        { webCodec: 'avc1.420028', mbCodec: 'avc' },
    ];
    for (const v of mp4Candidates) {
        try {
            const vs = await VideoEncoder.isConfigSupported({
                codec: v.webCodec, width: w, height: h, bitrate: 8_000_000, framerate: fps,
            });
            const as = await AudioEncoder.isConfigSupported({
                codec: 'mp4a.40.2', sampleRate: SAMPLE_RATE, numberOfChannels: 2, bitrate: 192_000,
            });
            if (vs.supported && as.supported) {
                return { container: 'mp4', vCodec: v.webCodec, mbVCodec: v.mbCodec, aCodec: 'mp4a.40.2', mbACodec: 'aac' };
            }
        } catch {}
    }

    const webmCandidates = [
        { webCodec: 'vp09.00.10.08', mbCodec: 'vp9' },
        { webCodec: 'vp8', mbCodec: 'vp8' },
    ];
    for (const v of webmCandidates) {
        try {
            const vs = await VideoEncoder.isConfigSupported({
                codec: v.webCodec, width: w, height: h, bitrate: 6_000_000, framerate: fps,
            });
            const as = await AudioEncoder.isConfigSupported({
                codec: 'opus', sampleRate: SAMPLE_RATE, numberOfChannels: 2, bitrate: 128_000,
            });
            if (vs.supported && as.supported) {
                return { container: 'webm', vCodec: v.webCodec, mbVCodec: v.mbCodec, aCodec: 'opus', mbACodec: 'opus' };
            }
        } catch {}
    }

    throw new Error('This browser cannot encode MP4 or WebM video.');
}

function makeFilename(shape, ext) {
    const d = new Date();
    const yyyy = d.getFullYear();
    const mm = String(d.getMonth() + 1).padStart(2, '0');
    const dd = String(d.getDate()).padStart(2, '0');
    return `Montage ${shape} ${yyyy}-${mm}-${dd}.${ext}`;
}

export async function exportVideo({ sequence, mediaByPath, engine, shape = 'wide', onProgress, signal }) {
    const dims = SHAPES[shape] || SHAPES.wide;
    const w = dims.w;
    const h = dims.h;
    const fps = sequence?.fps > 0 ? Math.round(sequence.fps) : 30;
    const totalFrames = Math.max(1, Math.round(sequence?.frames || fps));
    const totalSec = totalFrames / fps;

    checkAborted(signal);
    const chosen = await pickEncoders(w, h, fps);
    checkAborted(signal);

    const target = new BufferTarget();
    const format = chosen.container === 'mp4' ? new Mp4OutputFormat() : new WebMOutputFormat();
    const output = new Output({ format, target });
    const videoSource = new EncodedVideoPacketSource(chosen.mbVCodec);
    const audioSource = new EncodedAudioPacketSource(chosen.mbACodec);
    output.addVideoTrack(videoSource, { frameRate: fps });
    output.addAudioTrack(audioSource);
    await output.start();

    let videoEncoder = null;
    let audioEncoder = null;
    const inputs = [];
    const sinks = new Map();
    const stills = new Map();
    const titleHoldCanvases = new Map();
    const titleAnimCanvases = new Map();
    const reframePaths = new Map();
    const seqFps = sequence?.fps > 0 ? sequence.fps : fps;
    let muxError = null;
    let finalized = false;

    const closeSafe = (enc) => {
        if (!enc) return;
        try {
            if (enc.state !== 'closed') enc.close();
        } catch {}
    };

    try {
        // Prepare media decoders, stills, title overlays, and phone reframe paths.
        const story = sequence?.rows?.story || [];
        for (const c of story) {
            checkAborted(signal);
            if (!c.path) continue;
            if (isImage(c.path, mediaByPath)) {
                if (!stills.has(c.path)) {
                    const file = mediaByPath.get(c.path);
                    if (file) stills.set(c.path, await createImageBitmap(file));
                }
            } else if (!sinks.has(c.path)) {
                const file = mediaByPath.get(c.path);
                if (file) {
                    const input = new Input({ formats: ALL_FORMATS, source: new BlobSource(file) });
                    inputs.push(input);
                    const vt = await input.getPrimaryVideoTrack();
                    if (vt) sinks.set(c.path, new CanvasSink(vt, { width: w, height: h, fit: 'contain' }));
                }
            }
            if (shape === 'phone' && engine && !reframePaths.has(c.id)) {
                try {
                    const pathData = await engine.call('reframe', c.id, 'phone');
                    reframePaths.set(c.id, Array.isArray(pathData) ? pathData : []);
                } catch {
                    reframePaths.set(c.id, []);
                }
            }
        }

        const titleHoldCanvases = new Map();
        const titleAnimCanvases = new Map();
        const isTitleAnimatedAt = (tc, localSec) => {
            const durSec = seqFps > 0 ? (tc.frames || 0) / seqFps : 0;
            if (tc.kinetic) return true;
            if ((tc.animInSec || 0) > 0 && localSec < tc.animInSec) return true;
            if ((tc.animOutSec || 0) > 0 && durSec > 0 && localSec > durSec - tc.animOutSec) return true;
            return false;
        };
        const getTitleFrameCanvas = async (tc, localSec) => {
            if (!engine) return null;
            const animated = isTitleAnimatedAt(tc, localSec);
            if (!animated) {
                if (!titleHoldCanvases.has(tc.id)) {
                    const rgba = await engine.call('titleImage', tc.id, w, h);
                    if (rgba && rgba.length === w * h * 4) {
                        const oc = new OffscreenCanvas(w, h);
                        const octx = oc.getContext('2d');
                        octx.putImageData(new ImageData(new Uint8ClampedArray(rgba.buffer, rgba.byteOffset, rgba.byteLength), w, h), 0, 0);
                        titleHoldCanvases.set(tc.id, oc);
                    } else {
                        titleHoldCanvases.set(tc.id, null);
                    }
                }
                const img = titleHoldCanvases.get(tc.id);
                return img ? { canvas: img, animated: false } : null;
            }
            const qFrame = Math.max(0, Math.min(Math.max(0, (tc.frames || 1) - 1), Math.round((Math.floor(Math.max(0, localSec) * 15) / 15) * seqFps)));
            const key = `${tc.id}:f${qFrame}`;
            if (!titleAnimCanvases.has(key)) {
                const rgba = await engine.call('titleImageAt', tc.id, w, h, qFrame);
                if (rgba && rgba.length === w * h * 4) {
                    const oc = new OffscreenCanvas(w, h);
                    const octx = oc.getContext('2d');
                    octx.putImageData(new ImageData(new Uint8ClampedArray(rgba.buffer, rgba.byteOffset, rgba.byteLength), w, h), 0, 0);
                    titleAnimCanvases.set(key, oc);
                } else {
                    titleAnimCanvases.set(key, null);
                }
            }
            const img = titleAnimCanvases.get(key);
            return img ? { canvas: img, animated: true } : null;
        };

        // Mix and level audio once before encoding.
        onProgress?.(0.05);
        const mixedPcm = await mixSequence(sequence, mediaByPath, engine);
        checkAborted(signal);

        const packetQueue = [];
        videoEncoder = new VideoEncoder({
            output: (chunk, meta) => {
                packetQueue.push(videoSource.add(EncodedPacket.fromEncodedChunk(chunk), meta));
            },
            error: (err) => { muxError = err; },
        });
        videoEncoder.configure({
            codec: chosen.vCodec,
            width: w,
            height: h,
            bitrate: chosen.container === 'mp4' ? 8_000_000 : 6_000_000,
            framerate: fps,
        });

        audioEncoder = new AudioEncoder({
            output: (chunk, meta) => {
                packetQueue.push(audioSource.add(EncodedPacket.fromEncodedChunk(chunk), meta));
            },
            error: (err) => { muxError = err; },
        });
        audioEncoder.configure({
            codec: chosen.aCodec,
            sampleRate: SAMPLE_RATE,
            numberOfChannels: 2,
            bitrate: chosen.container === 'mp4' ? 192_000 : 128_000,
        });

        // Encode audio in 1024-frame planar chunks.
        const totalAudioFrames = Math.floor(mixedPcm.length / 2);
        const chunkFrames = 1024;
        for (let pos = 0; pos < totalAudioFrames; pos += chunkFrames) {
            checkAborted(signal);
            const n = Math.min(chunkFrames, totalAudioFrames - pos);
            const planar = new Float32Array(n * 2);
            for (let i = 0; i < n; ++i) {
                planar[i] = mixedPcm[(pos + i) * 2];
                planar[n + i] = mixedPcm[(pos + i) * 2 + 1];
            }
            const ad = new AudioData({
                format: 'f32-planar',
                sampleRate: SAMPLE_RATE,
                numberOfFrames: n,
                numberOfChannels: 2,
                timestamp: Math.round((pos / SAMPLE_RATE) * 1_000_000),
                data: planar,
            });
            audioEncoder.encode(ad);
            ad.close();
        }
        await audioEncoder.flush();
        closeSafe(audioEncoder);
        audioEncoder = null;

        // Render and encode each video frame sequentially with setTimeout(0) yield.
        const canvas = new OffscreenCanvas(w, h);
        const ctx = canvas.getContext('2d');

        const drawClipFrame = async (clip, tSec, alpha) => {
            if (!clip.path) return;
            const center = shape === 'phone'
                ? sampleReframe(reframePaths.get(clip.id), (clip.in / seqFps) + (tSec - clip.start / seqFps) * (clip.speed || 1))
                : { x: 0.5, y: 0.5 };
            const useFill = Boolean(clip.fill) || shape === 'phone';
            if (isImage(clip.path, mediaByPath)) {
                const bmp = stills.get(clip.path);
                if (bmp) withLookFilter(ctx, clip.look, () => drawReframed(ctx, bmp, bmp.width, bmp.height, w, h, useFill, alpha, center));
                return;
            }
            const sink = sinks.get(clip.path);
            if (!sink) return;
            const srcT = Math.max(0, (clip.in / seqFps) + (tSec - clip.start / seqFps) * (clip.speed || 1));
            const wrapped = await sink.getCanvas(srcT);
            if (wrapped?.canvas) {
                withLookFilter(ctx, clip.look, () => drawReframed(ctx, wrapped.canvas, wrapped.canvas.width, wrapped.canvas.height, w, h, useFill, alpha, center));
            }
        };

        for (let f = 0; f < totalFrames; ++f) {
            checkAborted(signal);
            if (muxError) throw muxError;

            const tSec = f / fps;
            ctx.fillStyle = '#000';
            ctx.fillRect(0, 0, w, h);

            for (let i = 0; i < story.length; ++i) {
                const c = story[i];
                const start = c.start / seqFps;
                const end = (c.start + c.frames) / seqFps;
                if (tSec < start || tSec >= end) continue;
                let alpha = 1;
                if (c.fadeIn && tSec - start < FADE_SEC) alpha *= Math.max(0, (tSec - start) / FADE_SEC);
                if (c.fadeOut && end - tSec < FADE_SEC) alpha *= Math.max(0, (end - tSec) / FADE_SEC);
                await drawClipFrame(c, tSec, alpha);
                if (c.dissolveAfter && i + 1 < story.length && end - tSec < FADE_SEC) {
                    await drawClipFrame(story[i + 1], tSec, 1 - (end - tSec) / FADE_SEC);
                }
            }

            for (const tc of sequence?.rows?.titles || []) {
                const start = tc.start / seqFps;
                const end = (tc.start + tc.frames) / seqFps;
                if (tSec < start || tSec >= end) continue;
                const localSec = Math.max(0, tSec - start);
                const entry = await getTitleFrameCanvas(tc, localSec);
                if (!entry?.canvas) continue;
                if (entry.animated) {
                    ctx.drawImage(entry.canvas, 0, 0, w, h);
                    continue;
                }
                let titleAlpha = 1;
                const ramp = 0.3;
                if (tc.animIn && localSec < ramp) titleAlpha *= Math.max(0, localSec / ramp);
                if (tc.animOut && end - tSec < ramp) titleAlpha *= Math.max(0, (end - tSec) / ramp);
                if (titleAlpha < 1) {
                    ctx.save();
                    ctx.globalAlpha = titleAlpha;
                    ctx.drawImage(entry.canvas, 0, 0, w, h);
                    ctx.restore();
                } else {
                    ctx.drawImage(entry.canvas, 0, 0, w, h);
                }
            }

            checkAborted(signal);
            const vf = new VideoFrame(canvas, {
                timestamp: Math.round(tSec * 1_000_000),
                duration: Math.round((1 / fps) * 1_000_000),
            });
            videoEncoder.encode(vf, { keyFrame: f % (fps * 2) === 0 });
            vf.close();

            onProgress?.(0.08 + 0.87 * ((f + 1) / totalFrames));
            await new Promise((r) => setTimeout(r, 0));
        }

        await videoEncoder.flush();
        closeSafe(videoEncoder);
        videoEncoder = null;

        await Promise.all(packetQueue);
        if (muxError) throw muxError;
        checkAborted(signal);

        videoSource.close();
        audioSource.close();
        await output.finalize();
        finalized = true;
        onProgress?.(1);

        const mime = chosen.container === 'mp4' ? 'video/mp4' : 'video/webm';
        const blob = new Blob([target.buffer], { type: mime });
        return { blob, filename: makeFilename(shape, chosen.container), mime, container: chosen.container, duration: totalSec };
    } finally {
        closeSafe(videoEncoder);
        closeSafe(audioEncoder);
        for (const bmp of stills.values()) bmp?.close?.();
        for (const input of inputs) input?.dispose?.();
        if (!finalized) {
            try { await output.cancel(); } catch {}
        }
    }
}

export function triggerDownload(blob, filename) {
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = filename;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
}
