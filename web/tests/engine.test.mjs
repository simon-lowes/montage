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

test('title image has the text\'s pixels', async () => {
    const s = await makeSession();
    const seq = JSON.parse(s.edit(JSON.stringify({ op: 'addTitle', at: 0, text: 'Hello' })));
    assert.equal(seq.ok, true);
    assert.equal(seq.rows.titles.length, 1);
    const clipId = seq.rows.titles[0].id;
    assert.equal(typeof s.titleImage, 'function', 'Session.titleImage must be exported');
    const rgba = s.titleImage(clipId, 320, 180);
    assert.equal(rgba.length, 320 * 180 * 4);
    let opaque = 0;
    let middleRowOpaque = 0;
    for (let y = 0; y < 180; ++y) {
        for (let x = 0; x < 320; ++x) {
            const a = rgba[(y * 320 + x) * 4 + 3];
            if (a > 0) opaque++;
            if (a > 0 && y >= 70 && y <= 110) middleRowOpaque++;
        }
    }
    assert.ok(opaque > 50, `expected opaque title pixels, got ${opaque}`);
    assert.ok(middleRowOpaque > 20, `expected middle-band pixels, got ${middleRowOpaque}`);
    s.delete();
});

test('reframe returns smoothed crop path or centred default', async () => {
    const s = await makeSession();
    const still = JSON.parse(s.addMedia(JSON.stringify({
        path: '/media/1/still.jpg', name: 'still.jpg', kind: 'still', duration: 4, width: 1920, height: 1080, fps: 30, hasAudio: false,
    })));
    const seq = JSON.parse(s.edit(JSON.stringify({ op: 'add', media: still.id, index: 0 })));
    const clipId = seq.rows.story[0].id;
    assert.equal(typeof s.reframe, 'function', 'Session.reframe must be exported');
    const path = JSON.parse(s.reframe(clipId, 'phone'));
    assert.ok(Array.isArray(path) && path.length >= 1, JSON.stringify(path));
    assert.equal(path[0].x, 0.5);
    assert.equal(path[0].y, 0.5);
    s.delete();
});

test('looks, setLook, addStarterTitle, exportProject, and idea mediaPaths', async () => {
    const s = await makeSession();
    const looks = JSON.parse(s.looks());
    assert.ok(Array.isArray(looks) && looks.length >= 5, JSON.stringify(looks));
    const lookIds = new Set(looks.map((l) => l.id));
    for (const id of ['warm', 'cool', 'vivid', 'faded', 'black_white']) {
        assert.ok(lookIds.has(id), `missing look ${id}`);
    }

    const still = JSON.parse(s.addMedia(JSON.stringify({
        path: '/media/1/harbour.jpg',
        name: 'harbour.jpg',
        kind: 'still',
        duration: 5.0,
        width: 1920,
        height: 1080,
        fps: 30,
        hasAudio: false,
    })));
    s.addFrames('/media/1/harbour.jpg', new Float64Array([0]), makeSolidFrames(1, 80, 120, 170));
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
    s.setSound('/media/2/beat.wav', makeBeatSound(30, 120));
    JSON.parse(s.analyse(still.id));
    JSON.parse(s.analyse(song.id));

    const ideas = JSON.parse(s.ideas(3));
    assert.ok(ideas.length >= 1, JSON.stringify(ideas));
    assert.ok(Array.isArray(ideas[0].mediaPaths) && ideas[0].mediaPaths.length >= 1, JSON.stringify(ideas[0]));

    let seq = JSON.parse(s.edit(JSON.stringify({ op: 'add', media: still.id, index: 0 })));
    const clipId = seq.rows.story[0].id;
    seq = JSON.parse(s.edit(JSON.stringify({ op: 'setLook', clip: clipId, look: 'warm' })));
    assert.equal(seq.ok, true);
    assert.equal(seq.rows.story[0].look, 'warm');

    seq = JSON.parse(s.edit(JSON.stringify({
        op: 'addStarterTitle',
        at: 0,
        id: 'starter_title_lower_third',
        name: 'Lower third',
        params: { 'lower_third.name': 'Harbour walk', 'lower_third.role': 'Morning' },
        strings: {},
    })));
    assert.equal(seq.ok, true, JSON.stringify(seq));
    assert.equal(seq.rows.titles.length, 1);
    const titleId = seq.rows.titles[0].id;
    const rgba = s.titleImage(titleId, 320, 180);
    let opaque = 0;
    for (let i = 3; i < rgba.length; i += 4) {
        if (rgba[i] > 0) opaque++;
    }
    assert.ok(opaque > 20, `expected opaque starter title pixels at mid-clip, got ${opaque}`);

    const exportedRaw = s.exportProject();
    const exported = JSON.parse(exportedRaw);
    assert.ok(Array.isArray(exported.sequences) && exported.sequences.length >= 1, 'exportProject must include sequences');
    assert.ok(!exportedRaw.includes('/media/1/harbour.jpg'), 'exportProject should rewrite /media/<k>/<name> paths to bare filenames');
    assert.ok(exportedRaw.includes('harbour.jpg'), 'exportProject should preserve bare filename');
    s.delete();
});

test('45s stereo audio beat analysis is fast with LUT resampler', async () => {
    const s = await makeSession();
    const song = JSON.parse(s.addMedia(JSON.stringify({
        path: '/media/1/long-beat.ogg',
        name: 'long-beat.ogg',
        kind: 'audio',
        duration: 45.0,
        width: 0,
        height: 0,
        fps: 0,
        hasAudio: true,
    })));
    s.setSound('/media/1/long-beat.ogg', makeBeatSound(45, 118, 48000));
    const t0 = performance.now();
    const res = JSON.parse(s.analyse(song.id));
    const elapsedMs = performance.now() - t0;
    assert.equal(res.ok, true, JSON.stringify(res));
    assert.ok(Array.isArray(res.done) && res.done.includes('beats'), `expected beats detected, got ${JSON.stringify(res)}`);
    assert.ok(elapsedMs < 8000, `expected 45s beat analysis < 8000ms, took ${elapsedMs.toFixed(1)}ms`);
    s.delete();
});

test('titleImageAt renders progressive kinetic word-by-word frames', async () => {
    const s = await makeSession();
    const seq = JSON.parse(s.edit(JSON.stringify({
        op: 'addStarterTitle',
        at: 0,
        id: 'starter_title_kinetic',
        name: 'Word by word',
        params: { size: 96, bold: 1, shadow: 4, shadow_opacity: 50, text_anim: 1, text_anim_by: 1, text_anim_dur: 1.0, text_anim_out: 1 },
        strings: { text: 'Every frame tells a story' },
    })));
    assert.equal(seq.ok, true, JSON.stringify(seq));
    const tc = seq.rows.titles[0];
    assert.equal(tc.kinetic, true, `expected kinetic metadata, got ${JSON.stringify(tc)}`);
    assert.equal(typeof s.titleImageAt, 'function', 'Session.titleImageAt must be exported');

    const countOpaque = (rgba) => {
        let n = 0;
        for (let i = 3; i < rgba.length; i += 4) if (rgba[i] > 16) n++;
        return n;
    };
    const earlyOpaque = countOpaque(s.titleImageAt(tc.id, 320, 180, 2));
    const midOpaque = countOpaque(s.titleImageAt(tc.id, 320, 180, 45));
    assert.ok(midOpaque > earlyOpaque * 1.5, `expected mid frame (${midOpaque}) to reveal more pixels than early frame (${earlyOpaque})`);
    s.delete();
});
