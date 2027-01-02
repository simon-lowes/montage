// Generates 3 coastal painted sample clips in-browser (WebCodecs MP4/WebM with PNG fallback)
// plus the CC0 starter music track so visitors can explore Simple mode in one click.
import {
    BufferTarget,
    EncodedPacket,
    EncodedVideoPacketSource,
    Mp4OutputFormat,
    Output,
    WebMOutputFormat,
} from '../vendor/mediabunny.mjs';

const W = 640;
const H = 360;
const FPS = 15;

function paintDawn(ctx, t, dur) {
    const u = dur > 0 ? t / dur : 0;
    const sky = ctx.createLinearGradient(0, 0, 0, H * 0.78);
    sky.addColorStop(0, '#202648');
    sky.addColorStop(0.45, '#7e4e6e');
    sky.addColorStop(0.78, '#d98a5f');
    sky.addColorStop(1, '#f7c57c');
    ctx.fillStyle = sky;
    ctx.fillRect(0, 0, W, H);

    const sunX = W * (0.28 + 0.08 * u);
    const sunY = H * (0.64 - 0.14 * u);
    const glow = ctx.createRadialGradient(sunX, sunY, 10, sunX, sunY, 180);
    glow.addColorStop(0, 'rgba(255, 240, 190, 0.95)');
    glow.addColorStop(0.28, 'rgba(255, 196, 120, 0.48)');
    glow.addColorStop(1, 'rgba(255, 160, 90, 0)');
    ctx.fillStyle = glow;
    ctx.fillRect(0, 0, W, H);

    // Distant drifting cloud bands
    ctx.fillStyle = 'rgba(255, 224, 195, 0.18)';
    for (let i = 0; i < 4; i++) {
        const cx = ((i * 190 + u * (45 + i * 10)) % (W + 220)) - 110;
        const cy = 62 + i * 28;
        ctx.beginPath();
        ctx.ellipse(cx, cy, 88 + i * 12, 14, 0, 0, Math.PI * 2);
        ctx.fill();
    }

    // Layered coastal hills with subtle parallax
    const drawHill = (baseY, amp, freq, shift, color) => {
        ctx.fillStyle = color;
        ctx.beginPath();
        ctx.moveTo(0, H);
        for (let x = 0; x <= W; x += 8) {
            const y = baseY - Math.sin(x * freq + shift) * amp - Math.sin(x * freq * 2.1 + shift * 1.4) * (amp * 0.35);
            ctx.lineTo(x, y);
        }
        ctx.lineTo(W, H);
        ctx.closePath();
        ctx.fill();
    };
    drawHill(245, 28, 0.008, 0.4 + u * 0.25, '#4c4668');
    drawHill(278, 22, 0.011, 2.1 + u * 0.45, '#332f49');
    drawHill(312, 16, 0.014, 4.0 + u * 0.75, '#1e1f2e');

    // Warm horizon mist band
    const mist = ctx.createLinearGradient(0, 230, 0, 290);
    mist.addColorStop(0, 'rgba(255, 210, 170, 0)');
    mist.addColorStop(0.5, 'rgba(255, 200, 150, 0.16)');
    mist.addColorStop(1, 'rgba(255, 210, 170, 0)');
    ctx.fillStyle = mist;
    ctx.fillRect(0, 230, W, 60);
}

function paintHarbour(ctx, t, dur) {
    const u = dur > 0 ? t / dur : 0;
    const sky = ctx.createLinearGradient(0, 0, 0, 210);
    sky.addColorStop(0, '#5a97c8');
    sky.addColorStop(0.65, '#9bc6e2');
    sky.addColorStop(1, '#dcebf2');
    ctx.fillStyle = sky;
    ctx.fillRect(0, 0, W, 210);

    // Soft clouds
    ctx.fillStyle = 'rgba(255, 255, 255, 0.65)';
    for (let i = 0; i < 3; i++) {
        const cx = ((110 + i * 220 + u * 30) % (W + 160)) - 80;
        const cy = 54 + (i % 2) * 24;
        ctx.beginPath();
        ctx.ellipse(cx, cy, 56, 15, 0, 0, Math.PI * 2);
        ctx.ellipse(cx - 22, cy + 5, 34, 12, 0, 0, Math.PI * 2);
        ctx.ellipse(cx + 26, cy + 4, 38, 13, 0, 0, Math.PI * 2);
        ctx.fill();
    }

    // Colourful harbour houses
    const houses = [
        [0, 56, 86, '#d9d3c7', '#6c3f34'],
        [54, 48, 72, '#e2b15b', '#4d3a34'],
        [100, 62, 92, '#c86e5c', '#3c434d'],
        [160, 52, 78, '#77a3a6', '#5a3931'],
        [210, 58, 96, '#d78f69', '#414954'],
        [266, 54, 80, '#eee6d6', '#69473a'],
        [318, 60, 88, '#668ab0', '#383d46'],
        [376, 50, 74, '#dec174', '#5b3c32'],
        [424, 62, 94, '#bf6464', '#39414a'],
        [484, 54, 82, '#8cb08f', '#533e34'],
        [536, 58, 90, '#d8c5a8', '#414a56'],
        [592, 52, 78, '#7f99bd', '#5f3b31'],
    ];
    for (const [x, w, h, wall, roof] of houses) {
        const top = 212 - h;
        ctx.fillStyle = wall;
        ctx.fillRect(x, top, w, h);
        ctx.fillStyle = roof;
        ctx.beginPath();
        ctx.moveTo(x - 3, top + 2);
        ctx.lineTo(x + w / 2, top - 16);
        ctx.lineTo(x + w + 3, top + 2);
        ctx.closePath();
        ctx.fill();
        ctx.fillStyle = 'rgba(30, 38, 52, 0.55)';
        for (let wy = top + 14; wy < 194; wy += 24) {
            ctx.fillRect(x + 11, wy, 10, 13);
            ctx.fillRect(x + w - 21, wy, 10, 13);
        }
    }

    // Quay wall
    ctx.fillStyle = '#4f5259';
    ctx.fillRect(0, 210, W, 16);

    // Water with shimmering glints
    const sea = ctx.createLinearGradient(0, 226, 0, H);
    sea.addColorStop(0, '#36688a');
    sea.addColorStop(1, '#1c3e56');
    ctx.fillStyle = sea;
    ctx.fillRect(0, 226, W, H - 226);

    ctx.fillStyle = 'rgba(215, 240, 255, 0.25)';
    for (let i = 0; i < 24; i++) {
        const rx = ((i * 83 + Math.sin(t * 1.4 + i) * 18) % W + W) % W;
        const ry = 236 + (i % 8) * 15;
        ctx.fillRect(rx, ry, 22 + (i % 4) * 10, 2);
    }

    // Gently rocking sailboats
    const boats = [
        { x: 130 + u * 54, y: 274, s: 0.9, hull: '#26496e', phase: 0.2 },
        { x: 350 - u * 42, y: 294, s: 1.05, hull: '#b5483a', phase: 1.7 },
        { x: 525 - u * 30, y: 266, s: 0.82, hull: '#38574f', phase: 3.1 },
    ];
    for (const b of boats) {
        const bob = Math.sin(t * 2.4 + b.phase) * 3.2;
        const tilt = Math.sin(t * 1.8 + b.phase) * 0.04;
        ctx.save();
        ctx.translate(b.x, b.y + bob);
        ctx.rotate(tilt);
        ctx.scale(b.s, b.s);
        // Sail
        ctx.fillStyle = '#f5f2ea';
        ctx.beginPath();
        ctx.moveTo(0, -58);
        ctx.lineTo(24, -8);
        ctx.lineTo(0, -8);
        ctx.closePath();
        ctx.fill();
        ctx.beginPath();
        ctx.moveTo(-3, -46);
        ctx.lineTo(-19, -8);
        ctx.lineTo(-3, -8);
        ctx.closePath();
        ctx.fill();
        // Hull
        ctx.fillStyle = b.hull;
        ctx.beginPath();
        ctx.moveTo(-28, -4);
        ctx.lineTo(28, -4);
        ctx.lineTo(20, 10);
        ctx.lineTo(-20, 10);
        ctx.closePath();
        ctx.fill();
        ctx.restore();
    }
}

function paintCamp(ctx, t, dur) {
    const u = dur > 0 ? t / dur : 0;
    const sky = ctx.createLinearGradient(0, 0, 0, 270);
    sky.addColorStop(0, '#090d1b');
    sky.addColorStop(0.6, '#15203b');
    sky.addColorStop(1, '#263356');
    ctx.fillStyle = sky;
    ctx.fillRect(0, 0, W, 270);

    // Subtle Milky Way glow band
    ctx.save();
    ctx.translate(W * 0.52, 110);
    ctx.rotate(-0.24);
    const band = ctx.createLinearGradient(0, -45, 0, 45);
    band.addColorStop(0, 'rgba(130, 165, 225, 0)');
    band.addColorStop(0.5, 'rgba(160, 190, 240, 0.14)');
    band.addColorStop(1, 'rgba(130, 165, 225, 0)');
    ctx.fillStyle = band;
    ctx.fillRect(-380, -45, 760, 90);
    ctx.restore();

    // Twinkling stars
    for (let i = 0; i < 65; i++) {
        const sx = (i * 197 + 31) % W;
        const sy = (i * 89 + 17) % 210;
        const alpha = 0.4 + 0.6 * (0.5 + 0.5 * Math.sin(t * (1.8 + (i % 4) * 0.6) + i));
        ctx.fillStyle = `rgba(240, 246, 255, ${alpha.toFixed(2)})`;
        ctx.fillRect(sx, sy, i % 9 === 0 ? 2.5 : 1.5, i % 9 === 0 ? 2.5 : 1.5);
    }

    // Distant ridge and pines
    ctx.fillStyle = '#0e1320';
    ctx.beginPath();
    ctx.moveTo(0, H);
    ctx.lineTo(0, 260);
    ctx.lineTo(140, 215);
    ctx.lineTo(290, 255);
    ctx.lineTo(445, 205);
    ctx.lineTo(W, 248);
    ctx.lineTo(W, H);
    ctx.closePath();
    ctx.fill();

    // Ground slope
    ctx.fillStyle = '#090c14';
    ctx.fillRect(0, 272, W, H - 272);

    // Pine silhouettes
    for (const [px, py, ph] of [[78, 286, 62], [116, 288, 48], [520, 282, 70], [568, 288, 52]]) {
        ctx.beginPath();
        ctx.moveTo(px, py - ph);
        ctx.lineTo(px + ph * 0.28, py);
        ctx.lineTo(px - ph * 0.28, py);
        ctx.closePath();
        ctx.fill();
    }

    // Warm tent glow
    const flicker = 0.92 + 0.08 * Math.sin(t * 7.2);
    const tg = ctx.createRadialGradient(320, 278, 8, 320, 278, 120);
    tg.addColorStop(0, `rgba(255, 178, 82, ${(0.55 * flicker).toFixed(2)})`);
    tg.addColorStop(1, 'rgba(255, 120, 40, 0)');
    ctx.fillStyle = tg;
    ctx.fillRect(180, 150, 280, 210);

    // Tent silhouette
    ctx.fillStyle = '#e59a47';
    ctx.beginPath();
    ctx.moveTo(278, 294);
    ctx.lineTo(320, 242);
    ctx.lineTo(362, 294);
    ctx.closePath();
    ctx.fill();
    ctx.fillStyle = '#fff0b8';
    ctx.beginPath();
    ctx.moveTo(311, 294);
    ctx.lineTo(320, 256);
    ctx.lineTo(329, 294);
    ctx.closePath();
    ctx.fill();

    // Rising embers
    for (let i = 0; i < 9; i++) {
        const ey = 282 - ((u * 90 + i * 24) % 105);
        const ex = 398 + Math.sin(t * 2.5 + i * 1.4) * 14 + i * 2;
        const ea = Math.max(0, 1 - (282 - ey) / 105);
        ctx.fillStyle = `rgba(255, 198, 96, ${ea.toFixed(2)})`;
        ctx.beginPath();
        ctx.arc(ex, ey, 2.2, 0, Math.PI * 2);
        ctx.fill();
    }
}

const SCENES = [
    { name: 'Dawn over the hills', duration: 6.0, paint: paintDawn },
    { name: 'Harbour quay', duration: 6.0, paint: paintHarbour },
    { name: 'Camp under the stars', duration: 6.0, paint: paintCamp },
];

async function pickSampleCodec() {
    if (typeof VideoEncoder !== 'function') return null;
    for (const c of [
        { container: 'mp4', webCodec: 'avc1.42001f', mbCodec: 'avc' },
        { container: 'mp4', webCodec: 'avc1.4d001f', mbCodec: 'avc' },
        { container: 'webm', webCodec: 'vp09.00.10.08', mbCodec: 'vp9' },
        { container: 'webm', webCodec: 'vp8', mbCodec: 'vp8' },
    ]) {
        try {
            const res = await VideoEncoder.isConfigSupported({
                codec: c.webCodec, width: W, height: H, bitrate: 1_800_000, framerate: FPS,
            });
            if (res.supported) return c;
        } catch {}
    }
    return null;
}

async function encodeSceneVideo(scene, codec) {
    const canvas = typeof OffscreenCanvas === 'function'
        ? new OffscreenCanvas(W, H)
        : Object.assign(document.createElement('canvas'), { width: W, height: H });
    const ctx = canvas.getContext('2d');
    const frames = Math.max(1, Math.round(scene.duration * FPS));

    const target = new BufferTarget();
    const format = codec.container === 'mp4' ? new Mp4OutputFormat() : new WebMOutputFormat();
    const output = new Output({ format, target });
    const videoSource = new EncodedVideoPacketSource(codec.mbCodec);
    output.addVideoTrack(videoSource, { frameRate: FPS });
    await output.start();

    const packetQueue = [];
    let encError = null;
    const encoder = new VideoEncoder({
        output: (chunk, meta) => {
            packetQueue.push(videoSource.add(EncodedPacket.fromEncodedChunk(chunk), meta));
        },
        error: (err) => { encError = err; },
    });
    encoder.configure({
        codec: codec.webCodec, width: W, height: H, bitrate: 1_800_000, framerate: FPS,
    });

    try {
        for (let i = 0; i < frames; i++) {
            if (encError) throw encError;
            scene.paint(ctx, i / FPS, scene.duration);
            const vf = new VideoFrame(canvas, {
                timestamp: Math.round((i / FPS) * 1_000_000),
                duration: Math.round((1 / FPS) * 1_000_000),
            });
            encoder.encode(vf, { keyFrame: i % FPS === 0 });
            vf.close();
            if (i % 6 === 5) await new Promise((r) => setTimeout(r, 0));
        }
        await encoder.flush();
        await Promise.all(packetQueue);
        if (encError) throw encError;
        videoSource.close();
        await output.finalize();
    } finally {
        try {
            if (encoder.state !== 'closed') encoder.close();
        } catch {}
    }

    const mime = codec.container === 'mp4' ? 'video/mp4' : 'video/webm';
    return new File([target.buffer], `${scene.name}.${codec.container}`, { type: mime });
}

async function encodeScenePng(scene) {
    const canvas = document.createElement('canvas');
    canvas.width = W;
    canvas.height = H;
    scene.paint(canvas.getContext('2d'), scene.duration * 0.4, scene.duration);
    const blob = await new Promise((resolve) => canvas.toBlob(resolve, 'image/png'));
    return new File([blob], `${scene.name}.png`, { type: 'image/png' });
}

const PREBUNDLED_CLIPS = [
    { file: 'aerial-sea.mp4', name: 'Aerial sea.mp4' },
    { file: 'summer-meadow.mp4', name: 'Summer meadow.mp4' },
    { file: 'golden-sunset.mp4', name: 'Golden sunset.mp4' },
];

export async function buildSampleKit(starterBaseUrl, onProgress = null) {
    onProgress?.('Loading sample clips…');
    try {
        const clipBase = new URL('../sample-clips/', import.meta.url);
        const clipPromises = PREBUNDLED_CLIPS.map(async (entry) => {
            const resp = await fetch(new URL(entry.file, clipBase));
            if (!resp.ok) throw new Error(`Sample clip missing: ${entry.file}`);
            const blob = await resp.blob();
            return new File([blob], entry.name, { type: 'video/mp4' });
        });
        const musicPromise = fetch(new URL('media/chill-lofi.ogg', starterBaseUrl))
            .then(async (resp) => {
                if (!resp.ok) return null;
                const blob = await resp.blob();
                const file = new File([blob], 'Chill lofi.ogg', { type: 'audio/ogg' });
                file.__montageRole = 'music';
                return file;
            })
            .catch(() => null);

        const [clips, music] = await Promise.all([Promise.all(clipPromises), musicPromise]);
        const out = [...clips];
        if (music) out.push(music);
        return out;
    } catch {
        // Offline/dev fallback: synthesize 6 s painted clips locally.
    }

    const files = [];
    const codec = await pickSampleCodec();
    for (let i = 0; i < SCENES.length; i++) {
        onProgress?.(`Creating sample clip ${i + 1} of ${SCENES.length}…`);
        if (codec) {
            try {
                files.push(await encodeSceneVideo(SCENES[i], codec));
                continue;
            } catch {
                // Fall back to painted PNG still if encoder fails mid-flight.
            }
        }
        files.push(await encodeScenePng(SCENES[i]));
    }

    onProgress?.('Loading sample music…');
    try {
        const resp = await fetch(new URL('media/chill-lofi.ogg', starterBaseUrl));
        if (resp.ok) {
            const blob = await resp.blob();
            const file = new File([blob], 'Chill lofi.ogg', { type: 'audio/ogg' });
            file.__montageRole = 'music';
            files.push(file);
        }
    } catch {
        // Music stays optional if offline.
    }
    return files;
}
