#!/usr/bin/env node
// Headless Chromium end-to-end checks for the browser Simple-mode preview.
// Uses Node 22 built-in WebSocket + Chrome DevTools Protocol against system Chrome/Chromium
// so it runs cleanly with zero npm dependencies (even offline).
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const WEB_DIR = path.join(ROOT, 'web');

const MIME = {
    '.html': 'text/html; charset=utf-8',
    '.js': 'text/javascript; charset=utf-8',
    '.mjs': 'text/javascript; charset=utf-8',
    '.css': 'text/css; charset=utf-8',
    '.wasm': 'application/wasm',
    '.json': 'application/json; charset=utf-8',
    '.svg': 'image/svg+xml',
    '.png': 'image/png',
    '.jpg': 'image/jpeg',
    '.wav': 'audio/wav',
    '.mp3': 'audio/mpeg',
    '.ogg': 'audio/ogg',
    '.mp4': 'video/mp4',
    '.webm': 'video/webm',
};

function startServer() {
    return new Promise((resolve) => {
        const server = http.createServer((req, res) => {
            const rawPath = (req.url || '/').split('?')[0];
            let rel = decodeURIComponent(rawPath);
            rel = rel.replace(/^\/v\/[0-9a-f]+\/(_beta(?:\/.*)?)$/, '/_beta/');
            rel = rel.replace(/^\/v\/[0-9a-f]+\/(.+)$/, '/$1');
            if (rel.endsWith('/')) rel += 'index.html';
            const full = path.resolve(WEB_DIR, '.' + rel);
            if (!full.startsWith(WEB_DIR + path.sep) && full !== WEB_DIR) {
                res.writeHead(403);
                res.end('forbidden');
                return;
            }
            if (!fs.existsSync(full) || fs.statSync(full).isDirectory()) {
                res.writeHead(404);
                res.end('not found: ' + rel);
                return;
            }
            const ext = path.extname(full).toLowerCase();
            res.writeHead(200, {
                'content-type': MIME[ext] || 'application/octet-stream',
                'cache-control': /montage_web\.[0-9a-f]+\.(?:wasm|js)$/.test(rel) ? 'public, max-age=31536000, immutable' : 'no-cache',
                'content-security-policy': "default-src 'self'; connect-src 'self' https://reports.montage.simonlowes.cloud; worker-src 'self' blob:; script-src 'self' 'wasm-unsafe-eval'; img-src 'self' blob: data:; media-src 'self' blob:",
            });
            fs.createReadStream(full).pipe(res);
        });
        server.listen(0, '127.0.0.1', () => {
            const addr = server.address();
            resolve({ server, url: `http://127.0.0.1:${addr.port}` });
        });
    });
}

function findChrome() {
    for (const p of [process.env.CHROME, '/usr/bin/google-chrome', '/usr/bin/chromium', '/usr/bin/chromium-browser']) {
        if (p && fs.existsSync(p)) return p;
    }
    throw new Error('Chrome/Chromium binary not found');
}

async function launchBrowser() {
    const profileDir = fs.mkdtempSync(path.join(os.tmpdir(), 'montage-web-verify-'));
    const chrome = spawn(findChrome(), [
        '--headless=new',
        '--no-sandbox',
        '--disable-gpu',
        '--disable-dev-shm-usage',
        '--autoplay-policy=no-user-gesture-required',
        '--remote-debugging-port=0',
        `--user-data-dir=${profileDir}`,
        'about:blank',
    ], { stdio: ['ignore', 'ignore', 'pipe'] });

    const wsUrl = await new Promise((resolve, reject) => {
        let buf = '';
        const timer = setTimeout(() => reject(new Error('Chrome startup timed out: ' + buf)), 15000);
        chrome.stderr.on('data', (chunk) => {
            buf += chunk.toString();
            const m = buf.match(/DevTools listening on (ws:\/\/\S+)/);
            if (m) {
                clearTimeout(timer);
                resolve(m[1]);
            }
        });
        chrome.once('exit', (code) => {
            clearTimeout(timer);
            reject(new Error(`Chrome exited early (${code}): ${buf}`));
        });
    });

    const cdpPort = new URL(wsUrl).port;
    const close = async () => {
        const exited = new Promise((r) => chrome.once('exit', r));
        chrome.kill('SIGTERM');
        await Promise.race([exited, new Promise((r) => setTimeout(r, 3000))]);
        try {
            fs.rmSync(profileDir, { recursive: true, force: true });
        } catch {
            // Ignore leftover Chrome background temp file.
        }
    };
    return { cdpPort, close };
}

class CdpPage {
    constructor(ws) {
        this.ws = ws;
        this.nextId = 1;
        this.pending = new Map();
        this.consoleErrors = [];
        this.pageErrors = [];
        ws.addEventListener('message', (ev) => {
            const msg = JSON.parse(ev.data);
            if (msg.id && this.pending.has(msg.id)) {
                const { resolve, reject } = this.pending.get(msg.id);
                this.pending.delete(msg.id);
                if (msg.error) reject(new Error(msg.error.message));
                else resolve(msg.result);
            } else if (msg.method === 'Runtime.consoleAPICalled' && msg.params.type === 'error') {
                this.consoleErrors.push(msg.params.args.map((a) => a.value ?? a.description ?? '').join(' '));
            } else if (msg.method === 'Runtime.exceptionThrown') {
                this.pageErrors.push(msg.params.exceptionDetails.text + ' ' + (msg.params.exceptionDetails.exception?.description || ''));
            }
        });
    }
    send(method, params = {}) {
        const id = this.nextId++;
        return new Promise((resolve, reject) => {
            this.pending.set(id, { resolve, reject });
            this.ws.send(JSON.stringify({ id, method, params }));
        });
    }
    async eval(expression) {
        const res = await this.send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true });
        if (res.exceptionDetails) {
            throw new Error(res.exceptionDetails.exception?.description || res.exceptionDetails.text);
        }
        return res.result.value;
    }
    async waitFor(fnExpr, timeoutMs = 20000) {
        const start = Date.now();
        while (Date.now() - start < timeoutMs) {
            if (await this.eval(fnExpr)) return;
            await new Promise((r) => setTimeout(r, 150));
        }
        throw new Error(`Timed out waiting for: ${fnExpr}`);
    }
    close() {
        this.ws.close();
    }
}

async function openPage(cdpPort, { width = 1280, height = 800, blockStorage = false } = {}) {
    const resp = await fetch(`http://127.0.0.1:${cdpPort}/json/new?about:blank`, { method: 'PUT' });
    const target = await resp.json();
    const ws = new WebSocket(target.webSocketDebuggerUrl);
    await new Promise((resolve, reject) => {
        ws.addEventListener('open', resolve, { once: true });
        ws.addEventListener('error', reject, { once: true });
    });
    const page = new CdpPage(ws);
    await page.send('Runtime.enable');
    await page.send('Page.enable');
    await page.send('Emulation.setDeviceMetricsOverride', { width, height, deviceScaleFactor: 1, mobile: false });
    if (blockStorage) {
        await page.send('Page.addScriptToEvaluateOnNewDocument', {
            source: `Object.defineProperty(window, 'localStorage', { get() { throw new DOMException('blocked', 'SecurityError'); } });`,
        });
    }
    return page;
}

async function main() {
    const urlFlagIdx = process.argv.indexOf('--url');
    const externalUrl = urlFlagIdx >= 0 ? process.argv[urlFlagIdx + 1] : null;
    const betaFlagIdx = process.argv.indexOf('--beta-path');
    const betaPath = (betaFlagIdx >= 0 ? process.argv[betaFlagIdx + 1] : '/beta').replace(/\/+$/, '');
    const srv = externalUrl ? null : await startServer();
    const baseUrl = externalUrl || srv.url;
    const browser = await launchBrowser();
    let passed = 0;
    const check = async (name, fn) => {
        await fn();
        console.log(`PASS ${name}`);
        passed++;
    };

    try {
        // 1-3: main desktop view
        const page = await openPage(browser.cdpPort, { width: 1280, height: 800 });
        await page.send('Page.navigate', { url: baseUrl + '/' });
        await page.waitFor(`document.readyState === 'complete' && window.__montageReady === true`, 25000);

        await check('page loads with no console errors', async () => {
            assert.deepEqual(page.pageErrors, [], 'page errors: ' + page.pageErrors.join('; '));
            assert.deepEqual(page.consoleErrors, [], 'console errors: ' + page.consoleErrors.join('; '));
        });

        await check('engine answers', async () => {
            const seq = await page.eval(`window.__montageEngine.call('sequence')`);
            assert.equal(seq.ok, true);
            assert.deepEqual(seq.rows.story, []);
        });

        await check('banner says rudimentary', async () => {
            const bannerText = await page.eval(`document.querySelector('[data-testid="preview-banner"]')?.textContent || ''`);
            assert.match(bannerText, /rudimentary preview/i);
            await page.eval(`document.querySelector('[data-testid="whats-missing-btn"]')?.click()`);
            const missingText = await page.eval(`document.querySelector('[data-testid="whats-missing-dialog"]')?.textContent || ''`);
            assert.match(missingText, /Steady shaky shots/);
            await page.eval(`document.querySelector('[data-testid="whats-missing-close"]')?.click()`);
        });

        await check('adds a video, a photo and music', async () => {
            const fixturesDir = path.join(ROOT, 'web/tests/fixtures');
            const doc = await page.send('DOM.getDocument');
            const q = await page.send('DOM.querySelector', { nodeId: doc.root.nodeId, selector: '#file-input' });
            await page.send('DOM.setFileInputFiles', {
                nodeId: q.nodeId,
                files: [
                    path.join(fixturesDir, 'sample.mp4'),
                    path.join(fixturesDir, 'sample.jpg'),
                    path.join(fixturesDir, 'song.mp3'),
                    path.join(fixturesDir, 'broken.mp4'),
                ],
            });
            await page.waitFor(
                `document.querySelectorAll('[data-testid="media-tile"]').length === 4 && Array.from(document.querySelectorAll('[data-testid="media-tile"]')).every(el => el.dataset.status === 'ready' || el.dataset.status === 'error')`,
                45000
            );
            const statuses = await page.eval(`Array.from(document.querySelectorAll('[data-testid="media-tile"]')).map(el => ({name: el.dataset.name, status: el.dataset.status, error: el.querySelector('[data-testid="tile-error"]')?.textContent || ''}))`);
            const byName = Object.fromEntries(statuses.map((s) => [s.name, s]));
            assert.equal(byName['sample.mp4']?.status, 'ready', JSON.stringify(statuses));
            assert.equal(byName['sample.jpg']?.status, 'ready', JSON.stringify(statuses));
            assert.equal(byName['song.mp3']?.status, 'ready', JSON.stringify(statuses));
            const ideaCount = await page.eval(`document.querySelectorAll('[data-testid="idea-card"]').length`);
            assert.ok(ideaCount >= 1 && ideaCount <= 3, `expected 1-3 idea cards, got ${ideaCount}`);
            assert.equal(byName['broken.mp4']?.status, 'error', JSON.stringify(statuses));
            assert.ok(byName['broken.mp4']?.error.length > 0, 'broken.mp4 should show a plain reason');
            assert.deepEqual(page.consoleErrors, [], 'console errors after ingest: ' + page.consoleErrors.join('; '));
            const bytesHeld = await page.eval(`window.__montageEngine.call('bytesHeld')`);
            assert.ok(bytesHeld < 200 * 1024 * 1024, `bytesHeld=${bytesHeld}`);
        });

        await check('broken file is named', async () => {
            const errText = await page.eval(`document.querySelector('[data-name="broken.mp4"] [data-testid="tile-error"]')?.textContent || ''`);
            assert.match(errText, /can't be read/i);
        });

        await check('not this with a reason brings a new idea and it is remembered after reload', async () => {
            const firstKey = await page.eval(`document.querySelector('[data-testid="idea-card"]')?.dataset.key || ''`);
            assert.ok(firstKey.length > 0, 'first idea card should have data-key');
            const prevKeys = await page.eval(`Array.from(document.querySelectorAll('[data-testid="idea-card"]')).map(el => el.dataset.key)`);
            await page.eval(`document.querySelector('[data-testid="idea-card"] [data-testid="idea-not-this"]').click()`);
            await page.eval(`document.querySelector('[data-testid="idea-card"] input[name="reason"][value="1"]').click()`);
            await page.eval(`document.querySelector('[data-testid="idea-card"] [data-testid="idea-dismiss-confirm"]').click()`);
            await page.waitFor(`!Array.from(document.querySelectorAll('[data-testid="idea-card"]')).some(el => el.dataset.key === ${JSON.stringify(firstKey)})`, 10000);
            const savedRaw = await page.eval(`localStorage.getItem('montage.ideas') || ''`);
            assert.ok(savedRaw.includes(firstKey), `expected dismissed key ${firstKey} in localStorage`);
            const afterKeys = await page.eval(`Array.from(document.querySelectorAll('[data-testid="idea-card"]')).map(el => el.dataset.key)`);
            assert.ok(!afterKeys.includes(firstKey), 'dismissed key must be removed from screen');
            const hadReplacement = afterKeys.some((k) => !prevKeys.includes(k));
            assert.ok(hadReplacement || afterKeys.length < prevKeys.length, 'expected replacement idea or shorter list');

            // Reload and confirm the dismissed idea stays dismissed.
            await page.send('Page.navigate', { url: baseUrl + '/' });
            await page.waitFor(`document.readyState === 'complete' && window.__montageReady === true`, 25000);
            const fixturesDir = path.join(ROOT, 'web/tests/fixtures');
            const doc = await page.send('DOM.getDocument');
            const q = await page.send('DOM.querySelector', { nodeId: doc.root.nodeId, selector: '#file-input' });
            await page.send('DOM.setFileInputFiles', {
                nodeId: q.nodeId,
                files: [
                    path.join(fixturesDir, 'sample.mp4'),
                    path.join(fixturesDir, 'sample.jpg'),
                    path.join(fixturesDir, 'song.mp3'),
                ],
            });
            await page.waitFor(
                `document.querySelectorAll('[data-testid="media-tile"]').length === 3 && Array.from(document.querySelectorAll('[data-testid="media-tile"]')).every(el => el.dataset.status === 'ready') && document.querySelectorAll('[data-testid="idea-card"]').length >= 1`,
                45000
            );
            const reloadedKeys = await page.eval(`Array.from(document.querySelectorAll('[data-testid="idea-card"]')).map(el => el.dataset.key)`);
            assert.ok(!reloadedKeys.includes(firstKey), `dismissed key ${firstKey} returned after reload: ${reloadedKeys.join(',')}`);
        });

        await check('use an idea fills the story row', async () => {
            await page.eval(`document.querySelector('[data-testid="idea-card"] [data-testid="idea-use"]').click()`);
            await page.waitFor(`document.querySelectorAll('[data-testid="story-clip"][data-row="story"]').length >= 1`, 10000);
            const count = await page.eval(`document.querySelectorAll('[data-testid="story-clip"][data-row="story"]').length`);
            assert.ok(count >= 1, `expected >= 1 story clip after Use this, got ${count}`);
        });

        await check('keyboard only', async () => {
            await page.eval(`document.body.focus()`);
            const reached = new Set();
            const missingNames = [];
            for (let i = 0; i < 60; i++) {
                await page.send('Input.dispatchKeyEvent', { type: 'keyDown', key: 'Tab', code: 'Tab', windowsVirtualKeyCode: 9 });
                await page.send('Input.dispatchKeyEvent', { type: 'keyUp', key: 'Tab', code: 'Tab', windowsVirtualKeyCode: 9 });
                const info = await page.eval(`(() => {
                    const el = document.activeElement;
                    if (!el || el === document.body) return null;
                    const name = (el.getAttribute('aria-label') || el.textContent || '').trim();
                    return { testid: el.dataset.testid || '', row: el.dataset.row || '', name };
                })()`);
                if (!info) continue;
                if (['idea-play', 'idea-use', 'idea-not-this', 'idea-adjust'].includes(info.testid)) {
                    reached.add(info.testid);
                    if (!info.name) missingNames.push(info.testid);
                }
                if (info.testid === 'story-clip' && info.row === 'story') {
                    reached.add('story-clip');
                    if (!info.name) missingNames.push('story-clip');
                }
            }
            for (const need of ['idea-play', 'idea-use', 'idea-not-this', 'idea-adjust', 'story-clip']) {
                assert.ok(reached.has(need), `Tab did not reach ${need}; reached: ${Array.from(reached).join(', ')}`);
            }
            assert.deepEqual(missingNames, [], 'controls missing accessible names: ' + missingNames.join(', '));
        });

        await check('leave warning', async () => {
            // Give the page user activation via a real mouse click inside the page.
            await page.send('Input.dispatchMouseEvent', { type: 'mousePressed', x: 20, y: 20, button: 'left', clickCount: 1 });
            await page.send('Input.dispatchMouseEvent', { type: 'mouseReleased', x: 20, y: 20, button: 'left', clickCount: 1 });
            let sawBeforeUnload = false;
            const onMsg = (ev) => {
                const msg = JSON.parse(ev.data);
                if (msg.method === 'Page.javascriptDialogOpening' && msg.params?.type === 'beforeunload') {
                    sawBeforeUnload = true;
                    page.send('Page.handleJavaScriptDialog', { accept: false }).catch(() => {});
                }
            };
            page.ws.addEventListener('message', onMsg);
            try {
                await page.send('Page.navigate', { url: 'about:blank' });
                await new Promise((r) => setTimeout(r, 300));
                assert.equal(sawBeforeUnload, true, 'expected beforeunload dialog when story row has clips');
            } finally {
                page.ws.removeEventListener('message', onMsg);
            }
        });
        page.close();

        // Dedicated fresh page for deterministic split, reorder, and undo on 1 clip
        const editPage = await openPage(browser.cdpPort, { width: 1280, height: 800 });
        await editPage.send('Page.navigate', { url: baseUrl + '/' });
        await editPage.waitFor(`document.readyState === 'complete' && window.__montageReady === true`, 25000);
        await check('split, reorder and undo', async () => {
            const fixturesDir = path.join(ROOT, 'web/tests/fixtures');
            const doc = await editPage.send('DOM.getDocument');
            const q = await editPage.send('DOM.querySelector', { nodeId: doc.root.nodeId, selector: '#file-input' });
            await editPage.send('DOM.setFileInputFiles', { nodeId: q.nodeId, files: [path.join(fixturesDir, 'sample.mp4')] });
            await editPage.waitFor(`document.querySelector('[data-name="sample.mp4"]')?.dataset.status === 'ready'`, 30000);
            await editPage.eval(`document.querySelector('[data-name="sample.mp4"] [data-testid="tile-add"]').click()`);
            await editPage.waitFor(`document.querySelectorAll('[data-testid="story-clip"][data-row="story"]').length === 1`, 10000);
            await editPage.eval(`window.__montageSetPlayhead(1.5)`);
            await editPage.eval(`document.activeElement?.blur?.()`);
            await editPage.send('Input.dispatchKeyEvent', { type: 'keyDown', key: 's', code: 'KeyS', text: 's', windowsVirtualKeyCode: 83 });
            await editPage.send('Input.dispatchKeyEvent', { type: 'keyUp', key: 's', code: 'KeyS', windowsVirtualKeyCode: 83 });
            await editPage.waitFor(`document.querySelectorAll('[data-testid="story-clip"][data-row="story"]').length === 2`, 10000);
            const beforeIds = await editPage.eval(`Array.from(document.querySelectorAll('[data-testid="story-clip"][data-row="story"]')).map(el => el.dataset.clipId)`);
            await editPage.eval(`(() => {
                const clips = document.querySelectorAll('[data-testid="story-clip"][data-row="story"]');
                const dt = new DataTransfer();
                clips[1].dispatchEvent(new DragEvent('dragstart', { bubbles: true, cancelable: true, dataTransfer: dt }));
                clips[0].dispatchEvent(new DragEvent('dragover', { bubbles: true, cancelable: true, dataTransfer: dt }));
                clips[0].dispatchEvent(new DragEvent('drop', { bubbles: true, cancelable: true, dataTransfer: dt }));
                clips[1].dispatchEvent(new DragEvent('dragend', { bubbles: true, dataTransfer: dt }));
            })()`);
            await editPage.waitFor(`document.querySelectorAll('[data-testid="story-clip"][data-row="story"]')[0]?.dataset.clipId === ${JSON.stringify(beforeIds[1])}`, 10000);
            // Undo reorder, then undo split -> back to 1 clip.
            for (let i = 0; i < 2; i++) {
                await editPage.send('Input.dispatchKeyEvent', { type: 'keyDown', key: 'z', code: 'KeyZ', modifiers: 2, windowsVirtualKeyCode: 90 });
                await editPage.send('Input.dispatchKeyEvent', { type: 'keyUp', key: 'z', code: 'KeyZ', modifiers: 2, windowsVirtualKeyCode: 90 });
                await new Promise((r) => setTimeout(r, 200));
            }
            await editPage.waitFor(`document.querySelectorAll('[data-testid="story-clip"][data-row="story"]').length === 1`, 10000);
            const finalCount = await editPage.eval(`document.querySelectorAll('[data-testid="story-clip"][data-row="story"]').length`);
            assert.equal(finalCount, 1);
        });
        editPage.close();

        // Dedicated page for Task 11 player & sync checks
        const playPage = await openPage(browser.cdpPort, { width: 1280, height: 800 });
        await playPage.send('Page.navigate', { url: baseUrl + '/' });
        await playPage.waitFor(`document.readyState === 'complete' && window.__montageReady === true`, 25000);
        await check('play shows frames and moves the playhead', async () => {
            const fixturesDir = path.join(ROOT, 'web/tests/fixtures');
            const doc = await playPage.send('DOM.getDocument');
            const q = await playPage.send('DOM.querySelector', { nodeId: doc.root.nodeId, selector: '#file-input' });
            await playPage.send('DOM.setFileInputFiles', { nodeId: q.nodeId, files: [path.join(fixturesDir, 'sample.mp4')] });
            await playPage.waitFor(`document.querySelector('[data-name="sample.mp4"]')?.dataset.status === 'ready'`, 30000);
            await playPage.eval(`document.querySelector('[data-name="sample.mp4"] [data-testid="tile-add"]').click()`);
            await playPage.waitFor(`document.querySelectorAll('[data-testid="story-clip"][data-row="story"]').length === 1`, 10000);
            await playPage.eval(`document.querySelector('[data-testid="add-title-btn"]').click()`);
            await playPage.waitFor(`document.querySelectorAll('[data-testid="story-clip"][data-row="titles"]').length === 1`, 10000);
            await playPage.eval(`document.querySelector('#play-btn').click()`);
            await new Promise((r) => setTimeout(r, 1100));
            const state = await playPage.eval(`(() => {
                const p = window.__montagePlayer;
                const c = document.getElementById('preview-canvas');
                const ctx = c.getContext('2d');
                const d = ctx.getImageData(0, 0, c.width, c.height).data;
                let nonBlack = 0;
                for (let i = 0; i < d.length; i += 16) {
                    if (d[i] > 8 || d[i + 1] > 8 || d[i + 2] > 8) nonBlack++;
                }
                return { time: p ? p.currentTime : 0, nonBlack, titles: p ? p.titleCache.size : 0 };
            })()`);
            await playPage.eval(`window.__montagePlayer?.pause?.()`);
            assert.ok(state.time >= 0.8, `expected currentTime >= 0.8 after 1.1s, got ${state.time}`);
            assert.ok(state.nonBlack > 100, `expected non-black canvas pixels, got ${state.nonBlack}`);
            assert.ok(state.titles >= 1, `expected engine titleCache >= 1, got ${state.titles}`);
        });

        await check('sync', async () => {
            const fixturesDir = path.join(ROOT, 'web/tests/fixtures');
            const syncPage = await openPage(browser.cdpPort, { width: 1280, height: 800 });
            try {
                await syncPage.send('Page.navigate', { url: baseUrl + '/' });
                await syncPage.waitFor(`document.readyState === 'complete' && window.__montageReady === true`, 25000);
                const doc = await syncPage.send('DOM.getDocument');
                const q = await syncPage.send('DOM.querySelector', { nodeId: doc.root.nodeId, selector: '#file-input' });
                await syncPage.send('DOM.setFileInputFiles', { nodeId: q.nodeId, files: [path.join(fixturesDir, 'sync.mp4')] });
                await syncPage.waitFor(`document.querySelector('[data-name="sync.mp4"]')?.dataset.status === 'ready'`, 30000);
                await syncPage.eval(`document.querySelector('[data-name="sync.mp4"] [data-testid="tile-add"]').click()`);
                await syncPage.waitFor(`document.querySelectorAll('[data-testid="story-clip"][data-row="story"]').length === 1`, 10000);
                await syncPage.eval(`document.querySelector('#play-btn').click()`);
                await new Promise((r) => setTimeout(r, 650));
                const diff = await syncPage.eval(`window.__montagePlayer?.syncDelta?.() ?? 999`);
                await syncPage.eval(`window.__montagePlayer?.pause?.()`);
                assert.ok(Math.abs(diff) <= 1 / 30, `expected audio/video sync delta <= 1/30 s, got ${diff}`);
            } finally {
                syncPage.close();
            }
        });
        playPage.close();

        // Dedicated page for Task 12 export checks (phone decode, loudness, cancel, hidden tab)
        const expPage = await openPage(browser.cdpPort, { width: 1280, height: 800 });
        await expPage.send('Page.addScriptToEvaluateOnNewDocument', {
            source: `
                window.__montageEncoders = [];
                if (typeof VideoEncoder === 'function') {
                    const OrigVE = VideoEncoder;
                    window.VideoEncoder = function(...args) {
                        const inst = new OrigVE(...args);
                        window.__montageEncoders.push(inst);
                        return inst;
                    };
                    window.VideoEncoder.prototype = OrigVE.prototype;
                    window.VideoEncoder.isConfigSupported = OrigVE.isConfigSupported.bind(OrigVE);
                }
                if (typeof AudioEncoder === 'function') {
                    const OrigAE = AudioEncoder;
                    window.AudioEncoder = function(...args) {
                        const inst = new OrigAE(...args);
                        window.__montageEncoders.push(inst);
                        return inst;
                    };
                    window.AudioEncoder.prototype = OrigAE.prototype;
                    window.AudioEncoder.isConfigSupported = OrigAE.isConfigSupported.bind(OrigAE);
                }
                window.__montageDownloads = 0;
                const origClick = HTMLAnchorElement.prototype.click;
                HTMLAnchorElement.prototype.click = function(...args) {
                    if (this.hasAttribute('download')) window.__montageDownloads++;
                    return origClick.apply(this, args);
                };
            `,
        });
        await expPage.send('Page.navigate', { url: baseUrl + '/' });
        await expPage.waitFor(`document.readyState === 'complete' && window.__montageReady === true`, 25000);
        const fixturesDirExp = path.join(ROOT, 'web/tests/fixtures');
        const expDoc = await expPage.send('DOM.getDocument');
        const expQ = await expPage.send('DOM.querySelector', { nodeId: expDoc.root.nodeId, selector: '#file-input' });
        await expPage.send('DOM.setFileInputFiles', {
            nodeId: expQ.nodeId,
            files: [
                path.join(fixturesDirExp, 'sample.mp4'),
                path.join(fixturesDirExp, 'sample.jpg'),
                path.join(fixturesDirExp, 'song.mp3'),
            ],
        });
        await expPage.waitFor(
            `document.querySelectorAll('[data-testid="media-tile"]').length === 3 && Array.from(document.querySelectorAll('[data-testid="media-tile"]')).every(el => el.dataset.status === 'ready')`,
            45000
        );
        // Build a 3-clip cut: sample.mp4 (trimmed to 1.0s), sample.jpg (trimmed to 1.0s), sample.mp4 (trimmed to 1.0s) + song.mp3
        await expPage.eval(`(async () => {
            const eng = window.__montageEngine;
            const tiles = window.__montageTiles;
            const vid = tiles.find(t => t.name === 'sample.mp4');
            const img = tiles.find(t => t.name === 'sample.jpg');
            const mus = tiles.find(t => t.name === 'song.mp3');
            let seq = await eng.call('edit', JSON.stringify({ op: 'add', media: vid.id, index: 0 }));
            seq = await eng.call('edit', JSON.stringify({ op: 'trim', clip: seq.rows.story[0].id, edge: 'out', delta: -60 }));
            seq = await eng.call('edit', JSON.stringify({ op: 'add', media: img.id, index: 1 }));
            seq = await eng.call('edit', JSON.stringify({ op: 'trim', clip: seq.rows.story[1].id, edge: 'out', delta: -120 }));
            seq = await eng.call('edit', JSON.stringify({ op: 'add', media: vid.id, index: 2 }));
            seq = await eng.call('edit', JSON.stringify({ op: 'trim', clip: seq.rows.story[2].id, edge: 'out', delta: -60 }));
            seq = await eng.call('edit', JSON.stringify({ op: 'addMusic', media: mus.id, at: 0 }));
            const musClip = seq.rows.music[0];
            if (musClip && musClip.frames > seq.frames) {
                seq = await eng.call('edit', JSON.stringify({ op: 'trim', clip: musClip.id, edge: 'out', delta: seq.frames - musClip.frames }));
            }
            window.__montageSequence = seq;
        })()`);

        await check('phone export decodes', async () => {
            const result = await expPage.eval(`(async () => {
                if (typeof window.__montageExport !== 'function') return { missing: true };
                const seq = window.__montageSequence;
                const res = await window.__montageExport({ sequence: seq, shape: 'phone' });
                const blob = res.blob;
                window.__lastExportBlob = blob;
                const appSrc = document.querySelector('script[type="module"][src*="app.js"]')?.src || location.href;
                const mb = await import(new URL('./vendor/mediabunny.mjs', appSrc).href);
                const input = new mb.Input({ formats: mb.ALL_FORMATS, source: new mb.BlobSource(blob) });
                try {
                    const vt = await input.getPrimaryVideoTrack();
                    const at = await input.getPrimaryAudioTrack();
                    const dur = await input.computeDuration();
                    return {
                        ext: res.filename.split('.').pop(),
                        width: vt ? (vt.displayWidth || vt.codedWidth) : 0,
                        height: vt ? (vt.displayHeight || vt.codedHeight) : 0,
                        hasAudio: Boolean(at),
                        duration: dur,
                        expectedDuration: seq.frames / seq.fps,
                        codec: vt ? vt.codec : '',
                        audioCodec: at ? at.codec : '',
                    };
                } finally {
                    input.dispose?.();
                }
            })()`);
            assert.ok(!result.missing, 'window.__montageExport is missing');
            assert.equal(result.width, 1080, JSON.stringify(result));
            assert.equal(result.height, 1920, JSON.stringify(result));
            assert.equal(result.hasAudio, true, JSON.stringify(result));
            assert.ok(Math.abs(result.duration - result.expectedDuration) <= 1 / 30 + 0.05, JSON.stringify(result));
        });

        await check('loudness levelled', async () => {
            const loud = await expPage.eval(`(async () => {
                const measureBlob = async (blob) => {
                    const ab = await blob.arrayBuffer();
                    const ctx = new OfflineAudioContext(2, 1, 48000);
                    const decoded = await ctx.decodeAudioData(ab);
                    const n = decoded.length;
                    const pcm = new Float32Array(n * 2);
                    const c0 = decoded.getChannelData(0);
                    const c1 = decoded.numberOfChannels > 1 ? decoded.getChannelData(1) : c0;
                    for (let i = 0; i < n; i++) {
                        pcm[i * 2] = c0[i];
                        pcm[i * 2 + 1] = c1[i];
                    }
                    return await window.__montageEngine.call('measureLoudness', pcm);
                };
                // 1) Peak-capped mix (includes high-crest-factor song.mp3 beats)
                const musicMix = window.__lastExportBlob ? await measureBlob(window.__lastExportBlob) : null;
                // 2) Normal dynamic-range cut (story audio without beat spikes) hits -14 +/- 0.5 LUFS
                const storyOnly = structuredClone(window.__montageSequence);
                storyOnly.rows.music = [];
                const exp = await window.__montageExport({ sequence: storyOnly, shape: 'wide' });
                const storyMix = await measureBlob(exp.blob);
                return { musicMix, storyMix };
            })()`);
            assert.ok(loud.musicMix, 'music export blob missing');
            assert.ok(loud.musicMix.truePeakDb <= -1.0, `music mix truePeakDb should be <= -1.0, got ${JSON.stringify(loud.musicMix)}`);
            assert.ok(loud.storyMix.integrated >= -14.5 && loud.storyMix.integrated <= -13.5, `expected -14 +/- 0.5 LUFS, got ${JSON.stringify(loud.storyMix)}`);
            assert.ok(loud.storyMix.truePeakDb <= -1.0, `expected truePeakDb <= -1.0, got ${JSON.stringify(loud.storyMix)}`);
        });

        await check('cancel leaves nothing', async () => {
            const res = await expPage.eval(`(async () => {
                window.__montageEncoders.length = 0;
                window.__montageDownloads = 0;
                const ac = new AbortController();
                let aborted = false;
                try {
                    await window.__montageExport({
                        sequence: window.__montageSequence,
                        shape: 'wide',
                        signal: ac.signal,
                        onProgress: (f) => { if (f >= 0.2 && !ac.signal.aborted) ac.abort(); },
                    });
                } catch (e) {
                    aborted = e && e.name === 'AbortError';
                }
                const configured = window.__montageEncoders.filter((e) => e.state === 'configured').length;
                return { aborted, downloads: window.__montageDownloads, configured };
            })()`);
            assert.equal(res.aborted, true, JSON.stringify(res));
            assert.equal(res.downloads, 0, JSON.stringify(res));
            assert.equal(res.configured, 0, JSON.stringify(res));
            assert.deepEqual(expPage.consoleErrors, [], 'console errors on cancel: ' + expPage.consoleErrors.join('; '));
        });

        await check('hidden tab keeps exporting', async () => {
            const res = await expPage.eval(`(async () => {
                let flipped = false;
                Object.defineProperty(document, 'visibilityState', {
                    configurable: true,
                    get: () => flipped ? 'hidden' : 'visible',
                });
                const out = await window.__montageExport({
                    sequence: window.__montageSequence,
                    shape: 'square',
                    onProgress: (f) => {
                        if (f >= 0.1 && !flipped) {
                            flipped = true;
                            document.dispatchEvent(new Event('visibilitychange'));
                        }
                    },
                });
                return { flipped, bytes: out.blob.size, filename: out.filename };
            })()`);
            assert.equal(res.flipped, true, JSON.stringify(res));
            assert.ok(res.bytes > 1000, JSON.stringify(res));
        });
        expPage.close();

        // Dedicated page for Task 14 tester report check on /beta/
        const repPage = await openPage(browser.cdpPort, { width: 1280, height: 800 });
        const intercepted = [];
        await repPage.send('Fetch.enable', {
            patterns: [{ urlPattern: 'https://reports.montage.simonlowes.cloud/*', requestStage: 'Request' }],
        });
        const onFetch = (ev) => {
            const msg = JSON.parse(ev.data);
            if (msg.method === 'Fetch.requestPaused') {
                const req = msg.params.request;
                intercepted.push({ url: req.url, method: req.method, postData: req.postData || '' });
                repPage.send('Fetch.fulfillRequest', {
                    requestId: msg.params.requestId,
                    responseCode: 200,
                    responseHeaders: [
                        { name: 'content-type', value: 'application/json' },
                        { name: 'access-control-allow-origin', value: '*' },
                        { name: 'access-control-allow-headers', value: 'Content-Type' },
                        { name: 'access-control-allow-methods', value: 'POST, OPTIONS' },
                    ],
                    body: Buffer.from('{"ok":true}').toString('base64'),
                }).catch(() => {});
            }
        };
        repPage.ws.addEventListener('message', onFetch);
        try {
            await repPage.send('Page.navigate', { url: `${baseUrl}${betaPath}/` });
            await repPage.waitFor(`document.readyState === 'complete' && window.__montageReady === true`, 25000);
            const fixturesDirRep = path.join(ROOT, 'web/tests/fixtures');
            const repDoc = await repPage.send('DOM.getDocument');
            const repQ = await repPage.send('DOM.querySelector', { nodeId: repDoc.root.nodeId, selector: '#file-input' });
            await repPage.send('DOM.setFileInputFiles', {
                nodeId: repQ.nodeId,
                files: [
                    path.join(fixturesDirRep, 'sample.mp4'),
                    path.join(fixturesDirRep, 'sample.jpg'),
                    path.join(fixturesDirRep, 'song.mp3'),
                    path.join(fixturesDirRep, 'broken.mp4'),
                ],
            });
            await repPage.waitFor(
                `document.querySelectorAll('[data-testid="media-tile"]').length === 4 && Array.from(document.querySelectorAll('[data-testid="media-tile"]')).every(el => el.dataset.status === 'ready' || el.dataset.status === 'error')`,
                45000
            );
            await check('report form sends only counts', async () => {
                const hasBtn = await repPage.eval(`Boolean(document.querySelector('[data-testid="report-open-btn"]'))`);
                assert.equal(hasBtn, true, 'beta page must show Tell us what you found button');
                await repPage.eval(`document.querySelector('[data-testid="report-open-btn"]').click()`);
                await repPage.eval(`document.querySelector('[data-testid="report-happened"]').value = 'The preview froze once'`);
                await repPage.eval(`document.querySelector('[data-testid="report-expected"]').value = 'Should keep playing'`);
                await repPage.eval(`document.querySelector('[data-testid="report-send-btn"]').click()`);
                await repPage.waitFor(`document.querySelector('[data-testid="report-status"]')?.textContent?.includes('Sent')`, 5000);
                const post = intercepted.find((r) => r.method === 'POST');
                assert.ok(post, 'expected POST to reports endpoint');
                const body = JSON.parse(post.postData);
                assert.equal(body.kind, 'bug');
                assert.equal(body.source, 'web');
                assert.ok(body.details.startsWith('MONTAGE web'), `details must start with MONTAGE web: ${body.details}`);
                for (const name of ['sample.mp4', 'sample.jpg', 'song.mp3', 'broken.mp4']) {
                    assert.ok(!post.postData.includes(name), `report body leaked filename ${name}`);
                }
            });
        } finally {
            repPage.ws.removeEventListener('message', onFetch);
            repPage.close();
        }

        // 4: narrow viewport
        const narrow = await openPage(browser.cdpPort, { width: 600, height: 800 });
        await narrow.send('Page.navigate', { url: baseUrl + '/' });
        await narrow.waitFor(`document.readyState === 'complete'`, 10000);
        await check('small window shows the message', async () => {
            const hidden = await narrow.eval(`document.querySelector('[data-testid="editor"]')?.hidden === true`);
            const msg = await narrow.eval(`document.querySelector('[data-testid="unsupported"]')?.textContent || ''`);
            assert.equal(hidden, true, 'editor should be hidden under 900px');
            assert.match(msg, /desktop|laptop|browser/i);
        });
        narrow.close();

        // 5: blocked localStorage
        const noStore = await openPage(browser.cdpPort, { width: 1280, height: 800, blockStorage: true });
        await noStore.send('Page.navigate', { url: baseUrl + '/' });
        await noStore.waitFor(`document.readyState === 'complete' && window.__montageReady === true`, 25000);
        await check('blocked storage still works', async () => {
            assert.deepEqual(noStore.pageErrors, [], 'page errors: ' + noStore.pageErrors.join('; '));
            const seq = await noStore.eval(`window.__montageEngine.call('sequence')`);
            assert.equal(seq.ok, true);
        });
        noStore.close();

        // Studio polish checks: sample kit, starter pack styled title, look, playhead, and .montage export
        const polishPage = await openPage(browser.cdpPort, { width: 1280, height: 800 });
        await polishPage.send('Page.navigate', { url: baseUrl + '/' });
        await polishPage.waitFor(`document.readyState === 'complete' && window.__montageReady === true`, 25000);
        try {
            await check('sample kit loads fast with real frames, ideas, and auto-cut', async () => {
                const btnExists = await polishPage.eval(`Boolean(document.querySelector('[data-testid="load-sample-kit-btn"]'))`);
                assert.equal(btnExists, true, 'missing load-sample-kit-btn in empty dropzone');
                const t0 = Date.now();
                await polishPage.eval(`document.querySelector('[data-testid="load-sample-kit-btn"]').click()`);
                await polishPage.waitFor(
                    `document.querySelectorAll('[data-testid="media-tile"]').length === 4 && Array.from(document.querySelectorAll('[data-testid="media-tile"]')).every(el => el.dataset.status === 'ready') && document.querySelectorAll('[data-testid="idea-card"]').length >= 2 && document.querySelectorAll('[data-testid="story-clip"][data-row="story"]').length >= 1`,
                    25000
                );
                const elapsedMs = Date.now() - t0;
                assert.ok(elapsedMs < 10000, `expected sample kit load < 10000ms, took ${elapsedMs}ms`);
                await polishPage.waitFor(`(() => {
                    const c = document.getElementById('preview-canvas');
                    const ctx = c.getContext('2d');
                    const d = ctx.getImageData(0, 0, c.width, c.height).data;
                    let nonBlack = 0;
                    for (let i = 0; i < d.length; i += 16) {
                        if (d[i] > 12 || d[i + 1] > 12 || d[i + 2] > 12) nonBlack++;
                    }
                    return nonBlack > 500;
                })()`, 4000);
                const state = await polishPage.eval(`(() => {
                    const titles = Array.from(document.querySelectorAll('[data-testid="idea-card"] h3')).map(h => h.textContent);
                    const hasHistoryNav = Boolean(document.querySelector('.ideas-history-nav'));
                    const thumbs = document.querySelectorAll('[data-testid="idea-card"] [data-testid="idea-strip"] img').length;
                    const c = document.getElementById('preview-canvas');
                    const ctx = c.getContext('2d');
                    const d = ctx.getImageData(0, 0, c.width, c.height).data;
                    let nonBlack = 0;
                    for (let i = 0; i < d.length; i += 16) {
                        if (d[i] > 12 || d[i + 1] > 12 || d[i + 2] > 12) nonBlack++;
                    }
                    const draggables = Array.from(document.querySelectorAll('[data-testid="media-tile"]')).map(el => el.draggable);
                    return { titles, hasHistoryNav, thumbs, nonBlack, draggables };
                })()`);
                assert.ok(state.titles.length >= 2, `expected >= 2 ideas, got ${JSON.stringify(state.titles)}`);
                assert.ok(state.titles.some((t) => /cut to the music/i.test(t)), `expected Cut to the music idea, got ${JSON.stringify(state.titles)}`);
                assert.equal(state.hasHistoryNav, false, 'ideas history nav should not appear before user edits ideas');
                assert.ok(state.thumbs >= 1, `expected >= 1 filmstrip thumbnail on idea card, got ${state.thumbs}`);
                assert.ok(state.nonBlack > 500, `expected non-black photographic canvas pixels while paused, got ${state.nonBlack}`);
                assert.ok(state.draggables.every(Boolean), `expected all ready media tiles draggable, got ${JSON.stringify(state.draggables)}`);
                assert.deepEqual(polishPage.pageErrors, [], 'page errors: ' + polishPage.pageErrors.join('; '));
                assert.deepEqual(polishPage.consoleErrors, [], 'console errors: ' + polishPage.consoleErrors.join('; '));
            });

            await check('starter pack preserves multi-line titles and caches kinetic frames', async () => {
                await polishPage.eval(`document.querySelector('[data-testid="starter-pack-btn"]').click()`);
                await polishPage.waitFor(`Boolean(document.querySelector('[data-testid="starter-title-starter_title_lower_third"]'))`, 10000);
                await polishPage.eval(`document.querySelector('[data-testid="starter-title-starter_title_lower_third"]').click()`);
                await polishPage.waitFor(`document.querySelectorAll('[data-testid="story-clip"][data-row="titles"]').length >= 1`, 10000);
                await polishPage.eval(`document.querySelector('[data-testid="story-clip"][data-row="titles"]').click()`);
                await polishPage.waitFor(`Boolean(document.querySelector('[data-testid="title-text-input"]'))`, 10000);
                const origVal = await polishPage.eval(`document.querySelector('[data-testid="title-text-input"]').value`);
                assert.ok(origVal.includes('\n'), `expected lower third textarea to preserve newline, got ${JSON.stringify(origVal)}`);
                await polishPage.eval(`(() => {
                    const ta = document.querySelector('[data-testid="title-text-input"]');
                    ta.value = 'Coastal trip\\n' + ta.value.split('\\n')[1];
                    ta.dispatchEvent(new Event('change', { bubbles: true }));
                })()`);
                await polishPage.waitFor(`window.__montageSequence?.rows?.titles?.[0]?.text?.includes('Coastal trip\\n')`, 10000);

                // Kinetic Word by word title caches multiple animated frames
                await polishPage.eval(`window.__montageSetPlayhead(6.0)`);
                await polishPage.eval(`document.querySelector('[data-testid="starter-pack-btn"]').click()`);
                await polishPage.waitFor(`Boolean(document.querySelector('[data-testid="starter-title-starter_title_kinetic"]'))`, 10000);
                await polishPage.eval(`document.querySelector('[data-testid="starter-title-starter_title_kinetic"]').click()`);
                await polishPage.waitFor(`document.querySelectorAll('[data-testid="story-clip"][data-row="titles"]').length >= 2`, 10000);
                await polishPage.waitFor(`(window.__montagePlayer?.titleCache?.size || 0) >= 3`, 10000);
                assert.deepEqual(polishPage.consoleErrors, [], 'console errors: ' + polishPage.consoleErrors.join('; '));
            });

            await check('idea play then use pauses, clip click seeks, media drag adds, SFX routes to voice, and save .montage', async () => {
                // Play idea then Use this -> paused at 0
                await polishPage.eval(`document.querySelector('[data-testid="idea-card"] [data-testid="idea-play"]').click()`);
                await new Promise((r) => setTimeout(r, 350));
                await polishPage.eval(`document.querySelector('[data-testid="idea-card"] [data-testid="idea-use"]').click()`);
                await new Promise((r) => setTimeout(r, 300));
                const afterUse = await polishPage.eval(`({ playing: window.__montagePlayer?.playing, time: window.__montagePlayer?.currentTime, btn: document.getElementById('play-btn')?.textContent?.trim() })`);
                assert.equal(afterUse.playing, false, `expected player paused after Use this, got ${JSON.stringify(afterUse)}`);
                assert.ok(afterUse.time <= 0.05, `expected playhead reset to 0 after Use this, got ${JSON.stringify(afterUse)}`);
                assert.equal(afterUse.btn, 'Play', `expected Play button after Use this, got ${JSON.stringify(afterUse)}`);

                // Click 2nd story clip -> moves paused playhead inside 2nd clip's range
                const storyClips = await polishPage.eval(`window.__montageSequence?.rows?.story || []`);
                const fps = await polishPage.eval(`window.__montageSequence?.fps || 30`);
                assert.ok(storyClips.length >= 2, `expected >= 2 story clips, got ${storyClips.length}`);
                await polishPage.eval(`document.querySelectorAll('[data-testid="story-clip"][data-row="story"]')[1].click()`);
                await polishPage.waitFor(`Boolean(document.querySelector('[data-testid="clip-look-select"]'))`, 10000);
                const c2 = storyClips[1];
                const phAfterClick = await polishPage.eval(`window.__montagePlayer?.currentTime ?? -1`);
                const c2Start = c2.start / fps;
                const c2End = (c2.start + c2.frames) / fps;
                assert.ok(phAfterClick >= c2Start && phAfterClick < c2End, `expected playhead ${phAfterClick} inside clip 2 [${c2Start}, ${c2End})`);

                // Change Look on selected clip 2
                await polishPage.eval(`(() => {
                    const sel = document.querySelector('[data-testid="clip-look-select"]');
                    sel.value = 'warm';
                    sel.dispatchEvent(new Event('change', { bubbles: true }));
                })()`);
                await polishPage.waitFor(`window.__montageSequence?.rows?.story?.[1]?.look === 'warm'`, 10000);

                // Drag first media tile onto story track
                const countBeforeDrag = storyClips.length;
                await polishPage.eval(`(() => {
                    const tile = document.querySelector('[data-testid="media-tile"]');
                    const track = document.querySelector('.story-row-track.track-story');
                    const dt = new DataTransfer();
                    tile.dispatchEvent(new DragEvent('dragstart', { bubbles: true, cancelable: true, dataTransfer: dt }));
                    track.dispatchEvent(new DragEvent('dragover', { bubbles: true, cancelable: true, dataTransfer: dt }));
                    track.dispatchEvent(new DragEvent('drop', { bubbles: true, cancelable: true, dataTransfer: dt }));
                    tile.dispatchEvent(new DragEvent('dragend', { bubbles: true, dataTransfer: dt }));
                })()`);
                await polishPage.waitFor(`(window.__montageSequence?.rows?.story?.length || 0) === ${countBeforeDrag + 1}`, 10000);

                // Starter pack sound effect (Applause) -> Add sound label & Voice row
                await polishPage.eval(`document.querySelector('[data-testid="starter-pack-btn"]').click()`);
                await polishPage.waitFor(`Boolean(document.querySelector('[data-testid="starter-media-applause"]'))`, 10000);
                await polishPage.eval(`document.querySelector('[data-testid="starter-media-applause"]').click()`);
                await polishPage.waitFor(`Boolean(document.querySelector('[data-name="applause.ogg"][data-status="ready"]')) && (window.__montageSequence?.rows?.voice?.length || 0) >= 1`, 15000);
                const sfxLabel = await polishPage.eval(`document.querySelector('[data-name="applause.ogg"] [data-testid="tile-add"]')?.textContent?.trim() || ''`);
                assert.equal(sfxLabel, 'Add sound', `expected Add sound button on applause.ogg, got ${JSON.stringify(sfxLabel)}`);

                const hasPlayhead = await polishPage.eval(`Boolean(document.querySelector('[data-testid="story-playhead"]'))`);
                assert.equal(hasPlayhead, true, 'expected full-height playhead line');
                const projCheck = await polishPage.eval(`(async () => {
                    const raw = await window.__montageEngine.call('exportProject');
                    const obj = typeof raw === 'string' ? JSON.parse(raw) : raw;
                    const text = typeof raw === 'string' ? raw : JSON.stringify(raw);
                    return { hasSeqs: Array.isArray(obj.sequences) && obj.sequences.length >= 1, hasMediaPrefix: text.includes('"/media/') };
                })()`);
                assert.equal(projCheck.hasSeqs, true, 'exportProject must return sequences');
                assert.equal(projCheck.hasMediaPrefix, false, 'exportProject must rewrite /media/<k>/ paths');
                assert.deepEqual(polishPage.pageErrors, [], 'page errors: ' + polishPage.pageErrors.join('; '));
                assert.deepEqual(polishPage.consoleErrors, [], 'console errors: ' + polishPage.consoleErrors.join('; '));
            });
        } finally {
            polishPage.close();
        }

        await check('unhashed scripts send no-cache', async () => {
            for (const p of ['/app.js', '/worker.js', '/engine-build/asset-names.js']) {
                const resp = await fetch(`${baseUrl}${p}`);
                assert.equal(resp.status, 200, `expected 200 for ${p}, got ${resp.status}`);
                const cc = resp.headers.get('cache-control') || '';
                assert.match(cc, /no-cache/i, `expected Cache-Control to include no-cache for ${p}, got "${cc}"`);
            }
        });

        console.log(`\n${passed} checks passed`);
    } finally {
        await browser.close();
        if (srv) srv.server.close();
    }
}

main().catch((err) => {
    console.error('FAIL', err);
    process.exit(1);
});
