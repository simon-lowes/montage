import { Engine } from './engine-client.js';
import { exportVideo, triggerDownload } from './export/export.js';
import { ingestFiles } from './media/analyse.js';
import { createIdeasView } from './ui/ideas.js';
import { Player } from './ui/player.js';
import { initReportForm } from './ui/report.js';
import { createStoryView } from './ui/story.js';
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

function fmtClock(sec) {
    const s = Math.max(0, Number(sec) || 0);
    const m = Math.floor(s / 60);
    const r = Math.floor(s % 60);
    return `${m}:${String(r).padStart(2, '0')}`;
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
    const storyEl = document.getElementById('story-rows');
    const addBtn = document.getElementById('add-media-btn');
    const fileInput = document.getElementById('file-input');
    const mediaPanel = document.querySelector('.media-panel');
    const previewCanvas = document.getElementById('preview-canvas');
    const playBtn = document.getElementById('play-btn');
    const fullscreenBtn = document.getElementById('fullscreen-btn');
    const scrubBar = document.getElementById('scrub-bar');
    const timeReadout = document.getElementById('time-readout');
    const splitBtn = document.getElementById('split-btn');
    const undoBtn = document.getElementById('undo-btn');
    const redoBtn = document.getElementById('redo-btn');
    const starterBase = new URL('./starter/', import.meta.url);

    let engine = null;
    let player = null;
    let currentSequence = null;
    let playheadSeconds = 0;

    const updateTimeUi = () => {
        const dur = player && player.seq
            ? player.duration()
            : (currentSequence && currentSequence.fps > 0 ? (currentSequence.frames || 0) / currentSequence.fps : 0);
        if (scrubBar) {
            scrubBar.max = String(dur);
            scrubBar.value = String(Math.min(playheadSeconds, dur));
        }
        if (timeReadout) {
            timeReadout.textContent = `${fmtClock(playheadSeconds)} / ${fmtClock(dur)}`;
        }
        if (playBtn && player) {
            playBtn.textContent = player.playing ? 'Pause' : 'Play';
            playBtn.setAttribute('aria-label', player.playing ? 'Pause' : 'Play');
        }
    };

    const setPlayhead = (sec) => {
        const dur = currentSequence && currentSequence.fps > 0
            ? (currentSequence.frames || 0) / currentSequence.fps
            : 0;
        playheadSeconds = Math.max(0, Math.min(dur > 0 ? dur : Math.max(0, Number(sec) || 0), Number(sec) || 0));
        if (player) player.seek(playheadSeconds);
        updateTimeUi();
    };
    window.__montageSetPlayhead = setPlayhead;
    scrubBar?.addEventListener('input', () => setPlayhead(Number(scrubBar.value)));

    const togglePlay = () => {
        if (!player) return;
        if (player.playing) player.pause();
        else player.play();
        updateTimeUi();
    };
    playBtn?.addEventListener('click', togglePlay);
    fullscreenBtn?.addEventListener('click', () => {
        if (document.fullscreenElement) document.exitFullscreen?.();
        else previewCanvas?.requestFullscreen?.();
    });
    window.addEventListener('keydown', (ev) => {
        const tag = ev.target?.tagName;
        if (tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT' || ev.target?.isContentEditable) return;
        if (ev.code === 'Space' && !ev.ctrlKey && !ev.metaKey && !ev.altKey && !ev.target?.closest?.('[data-testid="story-clip"]')) {
            ev.preventDefault();
            togglePlay();
        }
    });

    window.addEventListener('beforeunload', (ev) => {
        if (currentSequence?.rows?.story?.length > 0) {
            ev.preventDefault();
            ev.returnValue = '';
        }
    });

    let storyView = null;
    let ideasView = null;

    const onSequenceUpdated = (seq) => {
        currentSequence = seq;
        window.__montageSequence = seq;
        if (player) player.load(seq, filesByPath);
        updateTimeUi();
    };

    const paintTiles = () => renderTiles(tilesEl, tiles, {
        onAddToStory: async (tile) => {
            if (!engine || !tile.id || !storyView) return;
            const op = tile.kind === 'audio' ? 'addMusic' : 'add';
            await storyView.runEdit(
                op === 'addMusic' ? { op, media: tile.id, at: 0 } : { op, media: tile.id, index: -1 }
            );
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
        if (!engine || !ideasView) return;
        const ideas = await engine.call('ideas', 3);
        ideasView.setIdeas(Array.isArray(ideas) ? ideas : []);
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

        player = new Player(previewCanvas, {
            engine,
            onTime: (t) => {
                playheadSeconds = t;
                updateTimeUi();
            },
        });
        window.__montagePlayer = player;

        storyView = createStoryView(storyEl, {
            engine,
            getPlayheadSeconds: () => playheadSeconds,
            onSequence: onSequenceUpdated,
            onStatus: (msg) => { status.textContent = msg; },
            splitBtn,
            undoBtn,
            redoBtn,
        });
        ideasView = createIdeasView(ideasEl, {
            engine,
            getAudioItems: () => tiles.filter((t) => t.kind === 'audio' && t.id),
            onPlay: (previewSeq, idea) => {
                player.load(previewSeq, filesByPath);
                player.seek(0);
                player.play();
                updateTimeUi();
                status.textContent = `Previewing: ${idea.title || idea.recipe}`;
            },
            onSequence: (seq) => storyView.setSequence(seq),
            onPrefsChanged: writeSavedPrefs,
            onStatus: (msg) => { status.textContent = msg; },
        });

        const seq = await engine.call('sequence');
        storyView.setSequence(seq);
        window.__montageEngine = engine;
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

        const exportBtn = document.getElementById('export-btn');
        window.__montageExport = (opts = {}) => exportVideo({
            sequence: opts.sequence || currentSequence,
            mediaByPath: opts.mediaByPath || filesByPath,
            engine,
            shape: opts.shape || 'wide',
            onProgress: opts.onProgress,
            signal: opts.signal,
        });
        exportBtn?.addEventListener('click', () => {
            if (!currentSequence?.rows?.story?.length) {
                status.textContent = 'Add at least one clip to the story row before exporting';
                return;
            }
            const dlg = document.createElement('dialog');
            dlg.className = 'export-dialog';
            dlg.innerHTML = `
                <h2>Export video</h2>
                <label class="export-shape-row">
                    Shape
                    <select id="exp-shape">
                        <option value="wide">Widescreen (1920×1080)</option>
                        <option value="phone">Phone (1080×1920)</option>
                        <option value="square">Square (1080×1080)</option>
                    </select>
                </label>
                <progress id="exp-prog" max="1" value="0" hidden></progress>
                <p id="exp-status" class="empty-hint export-status-text"></p>
                <div class="dialog-row">
                    <button type="button" id="exp-cancel">Cancel</button>
                    <button type="button" class="primary" id="exp-go">Export</button>
                </div>
            `;
            document.body.appendChild(dlg);
            dlg.showModal();
            let ac = null;
            const prog = dlg.querySelector('#exp-prog');
            const st = dlg.querySelector('#exp-status');
            const go = dlg.querySelector('#exp-go');
            const cancel = dlg.querySelector('#exp-cancel');
            const shapeSel = dlg.querySelector('#exp-shape');
            const cleanup = () => {
                dlg.close();
                dlg.remove();
            };
            cancel.addEventListener('click', () => {
                if (ac) ac.abort();
                else cleanup();
            });
            go.addEventListener('click', async () => {
                ac = new AbortController();
                go.disabled = true;
                shapeSel.disabled = true;
                prog.hidden = false;
                st.textContent = 'Preparing…';
                try {
                    const out = await window.__montageExport({
                        shape: shapeSel.value,
                        signal: ac.signal,
                        onProgress: (f) => {
                            prog.value = f;
                            st.textContent = `Exporting… ${Math.round(f * 100)}%`;
                        },
                    });
                    triggerDownload(out.blob, out.filename);
                    status.textContent = `Exported ${out.filename}`;
                    cleanup();
                } catch (err) {
                    if (err && err.name === 'AbortError') {
                        status.textContent = 'Export cancelled';
                        cleanup();
                    } else {
                        st.textContent = err?.message || 'Export failed';
                        go.disabled = false;
                        shapeSel.disabled = false;
                    }
                } finally {
                    ac = null;
                }
            });
        });

        const forgetBtn = document.querySelector('[data-testid="forget-prefs-btn"]');
        forgetBtn?.addEventListener('click', async () => {
            await engine.call('forgetPreferences');
            clearSavedPrefs();
            await refreshIdeas();
            status.textContent = 'Idea preferences cleared';
        });
        initReportForm(() => tiles);
    } catch (err) {
        status.textContent = 'Engine failed to start';
        console.error(err);
    }
}

boot();
