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
                'cache-control': ext === '.html' ? 'no-cache' : 'public, max-age=3600',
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
        page.close();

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
