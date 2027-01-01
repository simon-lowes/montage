import assert from 'node:assert/strict';
import test from 'node:test';
import { createRequire } from 'node:module';

const require = createRequire(import.meta.url);
const MontageEngine = require('../engine-build/montage_web.js');

const ALLOWED_RECIPES = new Set([
    'best-moments',
    'music-cut',
    'level-sound',
    'lower-music',
    'brighten-shots',
    'add-title',
    'fades',
    'shorten',
]);

async function makeSession() {
    const mod = await MontageEngine();
    assert.equal(typeof mod.Session, 'function', 'Session must be exported by MontageEngine');
    return new mod.Session();
}

function makeSolidFrames(count, r = 100, g = 110, b = 120) {
    const bytes = new Uint8Array(count * 64 * 36 * 4);
    for (let i = 0; i < count * 64 * 36; ++i) {
        bytes[i * 4 + 0] = r;
        bytes[i * 4 + 1] = g;
        bytes[i * 4 + 2] = b;
        bytes[i * 4 + 3] = 255;
    }
    return bytes;
}

function makeBeatSound(seconds = 30, bpm = 120, rate = 48000) {
    const frames = Math.floor(seconds * rate);
    const out = new Float32Array(frames * 2);
    const beatSamples = Math.floor(rate * 60 / bpm);
    for (let i = 0; i < frames; ++i) {
        const pos = i % beatSamples;
        let v = 0;
        if (pos < 2400) {
            const env = Math.exp(-pos / 400);
            v = 0.6 * env * Math.sin(2 * Math.PI * 110 * pos / rate);
        }
        out[i * 2] = v;
        out[i * 2 + 1] = v;
    }
    return out;
}

test('adds a still and a song and offers ideas', async () => {
    const s = await makeSession();
    const still = JSON.parse(s.addMedia(JSON.stringify({
        path: '/media/1/photo.jpg',
        name: 'photo.jpg',
        kind: 'still',
        duration: 5.0,
        width: 1920,
        height: 1080,
        fps: 30,
        hasAudio: false,
    })));
    assert.ok(still.id > 0);
    s.addFrames('/media/1/photo.jpg', new Float64Array([0]), makeSolidFrames(1));

    const song = JSON.parse(s.addMedia(JSON.stringify({
        path: '/media/2/beat.wav',
        name: 'beat.wav',
        kind: 'audio',
        duration: 30.0,
        width: 0,
        height: 0,
        fps: 0,
        hasAudio: true,
    })));
    assert.ok(song.id > 0);
    s.setSound('/media/2/beat.wav', makeBeatSound(30, 120));

    JSON.parse(s.analyse(still.id));
    JSON.parse(s.analyse(song.id));

    const ideas = JSON.parse(s.ideas(3));
    assert.ok(Array.isArray(ideas) && ideas.length >= 1 && ideas.length <= 3, JSON.stringify(ideas));
    for (const idea of ideas) {
        assert.notEqual(idea.recipe, 'steady-shots');
        assert.ok(ALLOWED_RECIPES.has(idea.recipe), `unexpected recipe: ${idea.recipe}`);
    }
    s.delete();
});

test('edit and undo round trip', async () => {
    const s = await makeSession();
    const a = JSON.parse(s.addMedia(JSON.stringify({
        path: '/media/1/a.jpg', name: 'a.jpg', kind: 'still', duration: 4, width: 1920, height: 1080, fps: 30, hasAudio: false,
    })));
    const b = JSON.parse(s.addMedia(JSON.stringify({
        path: '/media/2/b.jpg', name: 'b.jpg', kind: 'still', duration: 4, width: 1920, height: 1080, fps: 30, hasAudio: false,
    })));
    let seq = JSON.parse(s.edit(JSON.stringify({ op: 'add', media: a.id, index: 0 })));
    assert.equal(seq.rows.story.length, 1);
    seq = JSON.parse(s.edit(JSON.stringify({ op: 'add', media: b.id, index: 0 })));
    assert.equal(seq.rows.story.length, 2);
    const secondId = seq.rows.story[1].id;
    seq = JSON.parse(s.edit(JSON.stringify({ op: 'move', clip: secondId, index: 0 })));
    assert.equal(seq.rows.story[0].id, secondId);

    seq = JSON.parse(s.undo());
    seq = JSON.parse(s.undo());
    assert.equal(seq.rows.story.length, 1);
    seq = JSON.parse(s.redo());
    assert.equal(seq.rows.story.length, 2);
    s.delete();
});

test('bad edit is refused', async () => {
    const s = await makeSession();
    const res = JSON.parse(s.edit(JSON.stringify({ op: 'trim', clip: 999, edge: 'out', delta: 10 })));
    assert.equal(res.ok, false);
    assert.ok(res.error);
    const seq = JSON.parse(s.sequence());
    assert.equal(seq.rows.story.length, 0);
    s.delete();
});

test('preferences round trip', async () => {
    const mod = await MontageEngine();
    const songSamples = makeBeatSound(30, 120);
    const setup = (s) => {
        const m = JSON.parse(s.addMedia(JSON.stringify({
            path: '/media/1/p.jpg', name: 'p.jpg', kind: 'still', duration: 5, width: 1920, height: 1080, fps: 30, hasAudio: false,
        })));
        s.addFrames('/media/1/p.jpg', new Float64Array([0]), makeSolidFrames(1));
        const song = JSON.parse(s.addMedia(JSON.stringify({
            path: '/media/2/beat.wav', name: 'beat.wav', kind: 'audio', duration: 30, width: 0, height: 0, fps: 0, hasAudio: true,
        })));
        s.setSound('/media/2/beat.wav', songSamples);
        s.analyse(m.id);
        s.analyse(song.id);
    };

    const s1 = new mod.Session();
    setup(s1);
    const ideas1 = JSON.parse(s1.ideas(3));
    assert.ok(ideas1.length >= 1, JSON.stringify(ideas1));
    const dismissedKey = ideas1[0].key;
    s1.dismissIdea(dismissedKey, 1);
    const prefsJson = s1.preferences();
    const prefsObj = JSON.parse(prefsJson);
    assert.ok(prefsObj.dismissed.length >= 1);
    s1.delete();

    const s2 = new mod.Session();
    s2.setPreferences(prefsJson);
    setup(s2);
    const ideas2 = JSON.parse(s2.ideas(3));
    assert.ok(!ideas2.some((i) => i.key === dismissedKey), 'dismissed idea should not reappear');
    s2.delete();
});

test('analysis of an unreadable file fails plainly', async () => {
    const s = await makeSession();
    const v = JSON.parse(s.addMedia(JSON.stringify({
        path: '/media/1/bad.mp4', name: 'bad.mp4', kind: 'video', duration: 5, width: 1920, height: 1080, fps: 30, hasAudio: false,
    })));
    const res = JSON.parse(s.analyse(v.id));
    assert.equal(res.failed.cuts, 'Its pictures could not be read');
    s.delete();
});

test('frames dropped after analysis', async () => {
    const s = await makeSession();
    const path = '/media/1/long.mp4';
    const v = JSON.parse(s.addMedia(JSON.stringify({
        path, name: 'long.mp4', kind: 'video', duration: 10, width: 1920, height: 1080, fps: 30, hasAudio: false,
    })));
    const count = 300;
    const times = new Float64Array(count);
    for (let i = 0; i < count; ++i) times[i] = i / 30;
    s.addFrames(path, times, makeSolidFrames(count));
    JSON.parse(s.analyse(v.id));
    assert.ok(s.bytesHeld() <= 41 * 64 * 36 * 4, `bytesHeld=${s.bytesHeld()}`);
    s.delete();
});
