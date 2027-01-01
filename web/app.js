import { Engine } from './engine-client.js';

const STORAGE_KEY = 'montage.ideas';
const MIN_WIDTH = 900;

function readSavedPrefs() {
    try {
        return window.localStorage.getItem(STORAGE_KEY);
    } catch {
        return null;
    }
}

export function writeSavedPrefs(jsonString) {
    try {
        window.localStorage.setItem(STORAGE_KEY, jsonString);
    } catch {
        // Storage blocked (e.g. private window): preferences simply do not persist.
    }
}

export function clearSavedPrefs() {
    try {
        window.localStorage.removeItem(STORAGE_KEY);
    } catch {
        // Ignore blocked storage.
    }
}

function browserSupported() {
    return typeof WebAssembly === 'object'
        && typeof VideoEncoder === 'function'
        && typeof VideoDecoder === 'function'
        && typeof AudioDecoder === 'function';
}

function updateViewportGate() {
    const editor = document.querySelector('[data-testid="editor"]');
    const unsupported = document.querySelector('[data-testid="unsupported"]');
    const reason = document.querySelector('[data-testid="unsupported-reason"]');
    const narrow = window.innerWidth < MIN_WIDTH;
    const noCodecs = !browserSupported();
    if (narrow || noCodecs) {
        editor.hidden = true;
        unsupported.hidden = false;
        reason.textContent = noCodecs
            ? 'This browser does not support WebCodecs and WebAssembly. Please use a current desktop version of Chrome, Edge, Firefox or Safari, or download Montage.'
            : 'Simple mode in the browser needs a desktop or laptop window at least 900 px wide. Widen the window, or download Montage below.';
        return false;
    }
    editor.hidden = false;
    unsupported.hidden = true;
    return true;
}

function wireMissingDialog() {
    const btn = document.querySelector('[data-testid="whats-missing-btn"]');
    const dlg = document.querySelector('[data-testid="whats-missing-dialog"]');
    const closeBtn = document.querySelector('[data-testid="whats-missing-close"]');
    if (!btn || !dlg) return;
    btn.addEventListener('click', () => {
        if (typeof dlg.showModal === 'function') dlg.showModal();
        else dlg.setAttribute('open', '');
    });
    if (closeBtn) {
        closeBtn.addEventListener('click', () => {
            if (typeof dlg.close === 'function') dlg.close();
            else dlg.removeAttribute('open');
        });
    }
}

async function boot() {
    wireMissingDialog();
    const status = document.querySelector('[data-testid="engine-status"]');
    const ok = updateViewportGate();
    window.addEventListener('resize', updateViewportGate);
    if (!ok) return;

    try {
        status.textContent = 'Starting engine…';
        const engine = await Engine.start();
        const saved = readSavedPrefs();
        if (saved) {
            await engine.call('setPreferences', saved);
        }
        const seq = await engine.call('sequence');
        window.__montageEngine = engine;
        window.__montageSequence = seq;
        window.__montageReady = true;
        status.textContent = 'Ready';
        const forgetBtn = document.querySelector('[data-testid="forget-prefs-btn"]');
        if (forgetBtn) {
            forgetBtn.addEventListener('click', async () => {
                await engine.call('forgetPreferences');
                clearSavedPrefs();
                status.textContent = 'Idea preferences cleared';
            });
        }
    } catch (err) {
        status.textContent = 'Engine failed to start';
        console.error(err);
    }
}

boot();
