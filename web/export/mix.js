// Mixes sequence audio at 48 kHz stereo and levels loudness to -14 LUFS capped at -1 dBTP.

const SAMPLE_RATE = 48000;
const TARGET_LUFS = -14.0;
const PEAK_CEILING_DB = -1.5; // leaves ~0.5 dB margin for lossy AAC/Opus inter-sample peaks
const FADE_SEC = 1.0;

function dbToGain(db) {
    if (!Number.isFinite(db)) return 1;
    if (db <= -48) return 0;
    return Math.pow(10, db / 20);
}

export function interleaveAudioBuffer(buffer) {
    const n = buffer.length;
    const out = new Float32Array(n * 2);
    const ch0 = buffer.getChannelData(0);
    const ch1 = buffer.numberOfChannels > 1 ? buffer.getChannelData(1) : ch0;
    for (let i = 0; i < n; ++i) {
        out[i * 2] = ch0[i];
        out[i * 2 + 1] = ch1[i];
    }
    return out;
}

export async function mixSequence(sequence, mediaByPath, engine) {
    const fps = sequence?.fps > 0 ? sequence.fps : 30;
    const durationSec = Math.max(0.1, (sequence?.frames || 0) / fps);
    const totalSamples = Math.max(1, Math.ceil(durationSec * SAMPLE_RATE));
    const ctx = new OfflineAudioContext(2, totalSamples, SAMPLE_RATE);

    const decodedCache = new Map();
    const loadAudio = async (path) => {
        if (decodedCache.has(path)) return decodedCache.get(path);
        const file = mediaByPath.get(path);
        if (!file) {
            decodedCache.set(path, null);
            return null;
        }
        try {
            const ab = await file.arrayBuffer();
            const buf = await ctx.decodeAudioData(ab);
            decodedCache.set(path, buf);
            return buf;
        } catch {
            decodedCache.set(path, null);
            return null;
        }
    };

    const scheduleRow = async (clips, isStory = false) => {
        for (let i = 0; i < (clips || []).length; ++i) {
            const c = clips[i];
            if (!c.path) continue;
            const buf = await loadAudio(c.path);
            if (!buf) continue;
            const start = Math.max(0, c.start / fps);
            const dur = Math.max(0.01, c.frames / fps);
            const speed = c.speed > 0 ? c.speed : 1;
            const offset = Math.max(0, c.in / fps);
            if (offset >= buf.duration) continue;

            const src = ctx.createBufferSource();
            src.buffer = buf;
            src.playbackRate.value = speed;

            const gain = ctx.createGain();
            const base = dbToGain(c.volumeDb || 0);
            gain.gain.setValueAtTime(base, start);

            const hasFadeIn = Boolean(c.fadeIn) || (isStory && i > 0 && clips[i - 1].dissolveAfter);
            const hasFadeOut = Boolean(c.fadeOut) || (isStory && Boolean(c.dissolveAfter) && i + 1 < clips.length);
            if (hasFadeIn) {
                const f = Math.min(FADE_SEC, dur * 0.5);
                gain.gain.setValueAtTime(0, start);
                gain.gain.linearRampToValueAtTime(base, start + f);
            }
            if (hasFadeOut) {
                const f = Math.min(FADE_SEC, dur * 0.5);
                gain.gain.setValueAtTime(base, Math.max(start, start + dur - f));
                gain.gain.linearRampToValueAtTime(0, start + dur);
            }

            src.connect(gain);
            gain.connect(ctx.destination);
            src.start(start, offset, dur * speed);
        }
    };

    await scheduleRow(sequence?.rows?.story, true);
    await scheduleRow(sequence?.rows?.music, false);
    await scheduleRow(sequence?.rows?.voice, false);

    const rendered = await ctx.startRendering();
    const pcm = interleaveAudioBuffer(rendered);

    if (engine) {
        const loud = await engine.call('measureLoudness', pcm.slice());
        if (loud && loud.valid && Number.isFinite(loud.integrated)) {
            let gainDb = TARGET_LUFS - loud.integrated;
            if (Number.isFinite(loud.truePeakDb) && loud.truePeakDb + gainDb > PEAK_CEILING_DB) {
                gainDb = PEAK_CEILING_DB - loud.truePeakDb;
            }
            const g = Math.pow(10, gainDb / 20);
            for (let i = 0; i < pcm.length; ++i) {
                pcm[i] = Math.max(-1, Math.min(1, pcm[i] * g));
            }
        }
    }

    return pcm;
}
