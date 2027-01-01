import { Engine } from './engine-client.js';
import { ingestFiles } from './media/analyse.js';
import { renderTiles } from './ui/tiles.js';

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

function renderBasicIdeas(container, ideas) {
    container.innerHTML = '';
    if (!ideas || ideas.length === 0) {
        const p = document.createElement('p');
        p.className = 'empty-hint';
        p.textContent = 'Add media to see up to three ideas built by Montage\'s own engine.';
        container.appendChild(p);
        return;
    }
    for (const idea of ideas) {
        const card = document.createElement('article');
        card.className = 'idea-card';
        card.dataset.testid = 'idea-card';
        const h3 = document.createElement('h3');
        h3.textContent = idea.title || idea.recipe;
        const why = document.createElement('p');
        why.className = 'idea-why';
        why.textContent = idea.why || '';
        const meta = document.createElement('div');
        meta.className = 'idea-meta';
        meta.textContent = `${Math.round(idea.seconds || 0)} s · ${idea.shape || 'Widescreen'}`;
        card.append(h3, why, meta);
        container.appendChild(card);
    }
}

async function boot() {
    wireMissingDialog();
    const status = document.querySelector('[data-testid="engine-status"]');
    const ok = updateViewportGate();
    window.addEventListener('resize', updateViewportGate);
    if (!ok) return;

    const tiles = [];
    const filesByPath = new Map();
    const tilesEl = document.getElementById('media-tiles');
    const ideasEl = document.getElementById('ideas-list');
    const addBtn = document.getElementById('add-media-btn');
    const fileInput = document.getElementById('file-input');
    const mediaPanel = document.querySelector('.media-panel');
    const starterBase = new URL('./starter/', import.meta.url);

    let engine = null;
    const paintTiles = () => renderTiles(tilesEl, tiles, {
        onAddToStory: async (tile) => {
            if (!engine || !tile.id) return;
            const op = tile.kind === 'audio' ? 'addMusic' : 'add';
            const seq = await engine.call('edit', JSON.stringify(
                op === 'addMusic' ? { op, media: tile.id, at: 0 } : { op, media: tile.id, index: -1 }
            ));
            if (seq && seq.ok !== false) window.__montageSequence = seq;
        },
        onAddSampleMusic: async () => {
            if (!engine) return;
            try {
                const resp = await fetch(new URL('media/chill-lofi.ogg', starterBase));
                if (!resp.ok) throw new Error('Sample music unavailable');
                const blob = await resp.blob();
                const file = new File([blob], 'chill-lofi.ogg', { type: 'audio/ogg' });
                await handleFiles([file]);
            } catch (err) {
                status.textContent = err.message || 'Could not load sample music';
            }
        },
    });

    const refreshIdeas = async () => {
        if (!engine) return;
        const ideas = await engine.call('ideas', 3);
        window.__montageIdeas = Array.isArray(ideas) ? ideas : [];
        renderBasicIdeas(ideasEl, window.__montageIdeas);
    };

    const handleFiles = async (fileList) => {
        if (!engine || !fileList || fileList.length === 0) return;
        await ingestFiles(Array.from(fileList), {
            engine,
            onTileUpdate: (tile) => {
                if (!tiles.includes(tile)) tiles.push(tile);
                paintTiles();
            },
            onEngineItem: (tile) => filesByPath.set(tile.path, tile.file),
            onIdeasRefresh: refreshIdeas,
        });
    };

    paintTiles();

    try {
        status.textContent = 'Starting engine…';
        engine = await Engine.start();
        const saved = readSavedPrefs();
        if (saved) await engine.call('setPreferences', saved);
        const seq = await engine.call('sequence');
        window.__montageEngine = engine;
        window.__montageSequence = seq;
        window.__montageTiles = tiles;
        window.__montageIdeas = [];
        window.__montageReady = true;
        status.textContent = 'Ready';

        addBtn?.addEventListener('click', () => fileInput?.click());
        fileInput?.addEventListener('change', () => {
            handleFiles(fileInput.files);
            fileInput.value = '';
        });
        mediaPanel?.addEventListener('dragover', (ev) => {
            ev.preventDefault();
            mediaPanel.classList.add('drag-over');
        });
        mediaPanel?.addEventListener('dragleave', () => mediaPanel.classList.remove('drag-over'));
        mediaPanel?.addEventListener('drop', (ev) => {
            ev.preventDefault();
            mediaPanel.classList.remove('drag-over');
            handleFiles(ev.dataTransfer?.files);
        });

        const forgetBtn = document.querySelector('[data-testid="forget-prefs-btn"]');
        forgetBtn?.addEventListener('click', async () => {
            await engine.call('forgetPreferences');
            clearSavedPrefs();
            status.textContent = 'Idea preferences cleared';
        });
    } catch (err) {
        status.textContent = 'Engine failed to start';
        console.error(err);
    }
}

boot();
