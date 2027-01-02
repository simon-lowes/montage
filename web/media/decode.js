// Browser media probing and decoding via Mediabunny (WebCodecs) + OfflineAudioContext.
import { ALL_FORMATS, BlobSource, CanvasSink, Input } from '../vendor/mediabunny.mjs';

export const FRAME_W = 64;
export const FRAME_H = 36;
export const SOUND_RATE = 48000;

const IMAGE_EXT = /\.(jpe?g|png|webp|gif|bmp)$/i;

export function isImageFile(file) {
    return (file.type && file.type.startsWith('image/')) || IMAGE_EXT.test(file.name || '');
}

function makeCanvas(w, h) {
    if (typeof OffscreenCanvas === 'function') return new OffscreenCanvas(w, h);
    const c = document.createElement('canvas');
    c.width = w;
    c.height = h;
    return c;
}

export async function probe(file) {
    if (isImageFile(file)) {
        try {
            const bmp = await createImageBitmap(file);
            const info = {
                kind: 'still',
                duration: 5.0,
                width: bmp.width,
                height: bmp.height,
                fps: 30,
                hasAudio: false,
                codec: file.type || 'image',
            };
            bmp.close?.();
            return info;
        } catch {
            return { error: "This file can't be read" };
        }
    }

    let input = null;
    try {
        input = new Input({ formats: ALL_FORMATS, source: new BlobSource(file) });
        const vt = await input.getPrimaryVideoTrack();
        const at = await input.getPrimaryAudioTrack();
        const duration = await input.computeDuration();

        if (vt) {
            const canDec = await vt.canDecode();
            if (!canDec) {
                const codec = (vt.codec || '').toLowerCase();
                if (codec.includes('hevc') || codec.includes('hev1') || codec.includes('hvc1')) {
                    return { error: "This browser can't read HEVC video" };
                }
                return { error: "This browser can't decode this video" };
            }
            let fps = 30;
            try {
                const stats = await vt.computePacketStats(24);
                if (stats && stats.averagePacketRate > 0 && Number.isFinite(stats.averagePacketRate)) {
                    fps = Math.min(120, Math.max(1, stats.averagePacketRate));
                }
            } catch {
                // Keep default 30 fps.
            }
            return {
                kind: 'video',
                duration: duration > 0 ? duration : 0,
                width: vt.displayWidth || vt.codedWidth || 0,
                height: vt.displayHeight || vt.codedHeight || 0,
                fps,
                hasAudio: Boolean(at),
                codec: vt.codec || 'video',
            };
        }

        if (at) {
            return {
                kind: 'audio',
                duration: duration > 0 ? duration : 0,
                width: 0,
                height: 0,
                fps: 0,
                hasAudio: true,
                codec: at.codec || 'audio',
            };
        }

        return { error: "This file can't be read" };
    } catch {
        return { error: "This file can't be read" };
    } finally {
        input?.dispose?.();
    }
}

export async function frames(file, info, onChunk) {
    const canvas = makeCanvas(FRAME_W, FRAME_H);
    const ctx = canvas.getContext('2d', { willReadFrequently: true });

    if (info.kind === 'still') {
        const bmp = await createImageBitmap(file);
        ctx.drawImage(bmp, 0, 0, FRAME_W, FRAME_H);
        bmp.close?.();
        const data = ctx.getImageData(0, 0, FRAME_W, FRAME_H).data;
        await onChunk(new Float64Array([0]), new Uint8Array(data.buffer.slice(0)), 1);
        return;
    }

    const input = new Input({ formats: ALL_FORMATS, source: new BlobSource(file) });
    try {
        const vt = await input.getPrimaryVideoTrack();
        if (!vt) return;
        const sink = new CanvasSink(vt, { width: FRAME_W, height: FRAME_H, fit: 'fill' });
        const frameBytes = FRAME_W * FRAME_H * 4;
        const chunkCap = Math.max(4, Math.min(30, Math.round(info.fps || 25)));
        let times = [];
        let bufs = [];
        const flush = async (t) => {
            if (times.length === 0) return;
            const tArr = new Float64Array(times);
            const rArr = new Uint8Array(times.length * frameBytes);
            for (let i = 0; i < bufs.length; ++i) rArr.set(bufs[i], i * frameBytes);
            times = [];
            bufs = [];
            const frac = info.duration > 0 ? Math.min(0.85, t / info.duration * 0.85) : 0.5;
            await onChunk(tArr, rArr, frac);
            // Yield so UI clicks stay responsive even on long files.
            await new Promise((r) => setTimeout(r, 0));
        };

        for await (const item of sink.canvases()) {
            ctx.drawImage(item.canvas, 0, 0, FRAME_W, FRAME_H);
            const data = ctx.getImageData(0, 0, FRAME_W, FRAME_H).data;
            times.push(item.timestamp || 0);
            bufs.push(new Uint8Array(data.buffer.slice(0)));
            if (times.length >= chunkCap) {
                await flush(item.timestamp || 0);
            }
        }
        await flush(info.duration || 0);
    } finally {
        input?.dispose?.();
    }
}

export async function sound(file) {
    const ab = await file.arrayBuffer();
    const ctx = new OfflineAudioContext(2, 1, SOUND_RATE);
    const decoded = await ctx.decodeAudioData(ab);
    const n = decoded.length;
    const out = new Float32Array(n * 2);
    const ch0 = decoded.getChannelData(0);
    const ch1 = decoded.numberOfChannels > 1 ? decoded.getChannelData(1) : ch0;
    for (let i = 0; i < n; ++i) {
        out[i * 2] = ch0[i];
        out[i * 2 + 1] = ch1[i];
    }
    return out;
}

export async function thumbnail(file, info) {
    try {
        if (info.kind === 'audio') return null;
        const c = makeCanvas(160, 90);
        const ctx = c.getContext('2d');
        if (info.kind === 'still') {
            const bmp = await createImageBitmap(file);
            ctx.drawImage(bmp, 0, 0, 160, 90);
            bmp.close?.();
        } else {
            const input = new Input({ formats: ALL_FORMATS, source: new BlobSource(file) });
            try {
                const vt = await input.getPrimaryVideoTrack();
                if (!vt) return null;
                const sink = new CanvasSink(vt, { width: 160, height: 90, fit: 'cover' });
                const first = await sink.getCanvas(Math.min(0.2, (info.duration || 0) * 0.1));
                if (first?.canvas) ctx.drawImage(first.canvas, 0, 0, 160, 90);
            } finally {
                input?.dispose?.();
            }
        }
        if (typeof c.convertToBlob === 'function') {
            return URL.createObjectURL(await c.convertToBlob({ type: 'image/jpeg', quality: 0.72 }));
        }
        return c.toDataURL('image/jpeg', 0.72);
    } catch {
        return null;
    }
}
