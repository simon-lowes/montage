import { Engine } from './engine-client.js';
import { exportVideo, triggerDownload } from './export/export.js';
import { ingestFiles } from './media/analyse.js';
import { buildSampleKit } from './media/samples.js';
import { iconEl } from './ui/icons.js';
import { createIdeasView } from './ui/ideas.js';
import { Player } from './ui/player.js';
import { initReportForm } from './ui/report.js';
import { initStarterPack } from './ui/starter.js';
import { createStoryView, syncSliderVars } from './ui/story.js';
import { renderTiles } from './ui/tiles.js';

const STORAGE_KEY = 'montage.ideas';
const MIN_WIDTH = 900;

function baseName(p) {
    if (!p) return 'audio.ogg';
    const idx = p.lastIndexOf('/');
    return idx >= 0 ? p.slice(idx + 1) : p;
}

function setButtonLabel(btn, iconName, label, trailingIcon = null) {
    if (!btn) return;
    btn.replaceChildren();
    if (iconName) btn.appendChild(iconEl(iconName));
    if (label) btn.appendChild(document.createTextNode(label));
    if (trailingIcon) btn.appendChild(iconEl(trailingIcon));
}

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
    const welcomeChooseBtn = document.getElementById('welcome-choose-btn');
    const overlaySampleBtn = document.querySelector('[data-testid="load-sample-kit-overlay-btn"]');
    const welcomeHeading = document.getElementById('welcome-heading');
    const welcomeCopy = document.getElementById('welcome-copy');
    const welcomeStatus = document.getElementById('welcome-status');
    const welcomeStatusText = document.getElementById('welcome-status-text');
    const starterBtn = document.getElementById('starter-pack-btn');
    const starterPopover = document.getElementById('starter-popover');
    const fileInput = document.getElementById('file-input');
    const mediaPanel = document.querySelector('.media-panel');
    const previewCanvas = document.getElementById('preview-canvas');
    const emptyOverlay = document.getElementById('player-empty-overlay');
    const previewPill = document.getElementById('idea-preview-pill');
    const previewLabel = document.getElementById('idea-preview-label');
    const exitPreviewBtn = document.getElementById('exit-preview-btn');
    const playBtn = document.getElementById('play-btn');
    const fullscreenBtn = document.getElementById('fullscreen-btn');
    const exportBtn = document.getElementById('export-btn');
    const scrubBar = document.getElementById('scrub-bar');
    const timeReadout = document.getElementById('time-readout');
    const addTitleBtn = document.getElementById('add-title-btn');
    const splitBtn = document.getElementById('split-btn');
    const undoBtn = document.getElementById('undo-btn');
    const redoBtn = document.getElementById('redo-btn');
    const zoomSlider = document.getElementById('story-zoom');
    const saveProjectBtn = document.getElementById('save-project-btn');
    const starterBase = new URL('./starter/', import.meta.url);

    // Apply crisp inline SVG icons to static toolbar controls.
    setButtonLabel(addBtn, 'plus', 'Add');
    setButtonLabel(starterBtn, 'starter', 'Starter pack', 'chevronDown');
    setButtonLabel(playBtn, 'play', 'Play');
    setButtonLabel(fullscreenBtn, 'fullscreen', 'Full screen');
    setButtonLabel(exportBtn, 'export', 'Export');
    setButtonLabel(addTitleBtn, 'title', 'Title');
    setButtonLabel(splitBtn, 'split', 'Split');
    setButtonLabel(undoBtn, 'undo', 'Undo');
    setButtonLabel(redoBtn, 'redo', 'Redo');
    setButtonLabel(saveProjectBtn, 'project', 'Save .montage');
    setButtonLabel(welcomeChooseBtn, 'plus', 'Choose files');
    setButtonLabel(overlaySampleBtn, 'sample', 'Try sample clips');

    let engine = null;
    let player = null;
    let currentSequence = null;
    let looksList = [];
    let playheadSeconds = 0;
    let lastPlaying = false;
    let previewingIdea = false;
    let loadingSamples = false;
    let ingestingCount = 0;
    let ingestLabel = '';
    let storyView = null;
    let ideasView = null;

    const syncEmptyOverlay = () => {
        if (!emptyOverlay) return;
        const hasClips = (currentSequence?.rows?.story?.length || 0) > 0
            || (currentSequence?.rows?.titles?.length || 0) > 0
            || (currentSequence?.rows?.music?.length || 0) > 0
            || (currentSequence?.rows?.voice?.length || 0) > 0;
        emptyOverlay.hidden = hasClips || previewingIdea;
        const busy = loadingSamples || ingestingCount > 0;
        const sampleBtns = document.querySelectorAll('[data-testid="load-sample-kit-btn"], [data-testid="load-sample-kit-overlay-btn"]');
        sampleBtns.forEach((b) => {
            b.disabled = busy;
            if (b === overlaySampleBtn) {
                b.hidden = !busy && tiles.length > 0;
            }
            setButtonLabel(b, 'sample', busy ? 'Loading…' : 'Try sample clips');
        });
        if (!emptyOverlay.hidden) {
            if (welcomeStatus) welcomeStatus.hidden = !busy;
            if (busy && welcomeStatusText) {
                welcomeStatusText.textContent = ingestLabel || 'Loading sample clips…';
            }
            if (welcomeHeading && welcomeCopy) {
                if (!busy && tiles.length > 0) {
                    welcomeHeading.textContent = 'Your media is ready';
                    welcomeCopy.textContent = 'Play or apply an Idea on the right, or drag clips into the Story row below.';
                } else {
                    welcomeHeading.textContent = 'Add photos, videos and music';
                    welcomeCopy.textContent = 'Montage builds up to three edit ideas right in your browser using the same C++ engine as the desktop app. Nothing leaves your computer.';
                }
            }
        }
    };

    const updateTimeUi = () => {
        const dur = player && player.seq
            ? player.duration()
            : (currentSequence && currentSequence.fps > 0 ? (currentSequence.frames || 0) / currentSequence.fps : 0);
        if (scrubBar) {
            scrubBar.max = String(dur);
            scrubBar.value = String(Math.min(playheadSeconds, dur));
            syncSliderVars(scrubBar);
        }
        if (timeReadout) {
            timeReadout.textContent = `${fmtClock(playheadSeconds)} / ${fmtClock(dur)}`;
        }
        if (playBtn && player && player.playing !== lastPlaying) {
            lastPlaying = player.playing;
            setButtonLabel(playBtn, lastPlaying ? 'pause' : 'play', lastPlaying ? 'Pause' : 'Play');
            playBtn.setAttribute('aria-label', lastPlaying ? 'Pause' : 'Play');
        }
        storyView?.setPlayheadSeconds(playheadSeconds);
    };

    const setPlayhead = (sec) => {
        const dur = player && player.seq
            ? player.duration()
            : (currentSequence && currentSequence.fps > 0 ? (currentSequence.frames || 0) / currentSequence.fps : 0);
        playheadSeconds = Math.max(0, Math.min(dur > 0 ? dur : Math.max(0, Number(sec) || 0), Number(sec) || 0));
        if (player) player.seek(playheadSeconds);
        updateTimeUi();
    };
    window.__montageSetPlayhead = setPlayhead;
    syncSliderVars(scrubBar);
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

    const clearPreviewPill = () => {
        previewingIdea = false;
        if (previewPill) previewPill.hidden = true;
        ideasView?.clearPlaying();
        syncEmptyOverlay();
    };

    exitPreviewBtn?.addEventListener('click', () => {
        clearPreviewPill();
        if (player && currentSequence) {
            player.pause();
            player.load(currentSequence, filesByPath);
            playheadSeconds = 0;
            player.seek(0);
            updateTimeUi();
        }
        status.textContent = 'Back to your cut';
    });

    const onSequenceUpdated = (seq) => {
        currentSequence = seq;
        window.__montageSequence = seq;
        if (previewingIdea) clearPreviewPill();
        if (player) player.load(seq, filesByPath);
        syncEmptyOverlay();
        updateTimeUi();
    };

    const getThumbForPath = (p) => tiles.find((t) => t.path === p)?.thumbUrl || '';
    const getFallbackThumbs = () => tiles.filter((t) => t.thumbUrl).map((t) => t.thumbUrl);

    const openPicker = () => fileInput?.click();

    const loadSampleMusic = async () => {
        if (!engine) return;
        try {
            status.textContent = 'Loading sample music…';
            const resp = await fetch(new URL('media/chill-lofi.ogg', starterBase));
            if (!resp.ok) throw new Error('Sample music unavailable');
            const blob = await resp.blob();
            const file = new File([blob], 'chill-lofi.ogg', { type: 'audio/ogg' });
            await handleFiles([file]);
            status.textContent = 'Added sample music';
        } catch (err) {
            status.textContent = err.message || 'Could not load sample music';
        }
    };

    const loadSampleKit = async () => {
        if (!engine || loadingSamples) return;
        loadingSamples = true;
        ingestLabel = 'Loading sample clips…';
        syncEmptyOverlay();
        try {
            const files = await buildSampleKit(starterBase, (msg) => {
                ingestLabel = msg;
                status.textContent = msg;
                syncEmptyOverlay();
            });
            ingestLabel = 'Analysing clips and music beat…';
            syncEmptyOverlay();
            await handleFiles(files);
            if (!(currentSequence?.rows?.story?.length > 0)) {
                const ideas = ideasView?.getIdeas?.() || [];
                const top = ideas.find((i) => i.recipe === 'music-cut') || ideas[0];
                if (top) {
                    const seq = await engine.call('useIdea', top.key);
                    if (seq && seq.ok !== false) {
                        if (player) player.pause();
                        playheadSeconds = 0;
                        storyView.setSequence(seq);
                        if (player) player.seek(0);
                        updateTimeUi();
                        status.textContent = 'Sample cut ready — press Play, try another Idea, or edit below';
                    }
                } else {
                    status.textContent = 'Sample kit ready — try an idea or edit the story row';
                }
            } else {
                status.textContent = 'Sample kit ready — try an idea or edit the story row';
            }
        } catch (err) {
            status.textContent = err?.message || 'Could not create sample clips';
        } finally {
            loadingSamples = false;
            ingestLabel = '';
            syncEmptyOverlay();
        }
    };

    const addTileToStory = async (tile) => {
        if (!engine || !tile?.id || !storyView) return;
        const fps = currentSequence?.fps || 30;
        const atFrame = Math.max(0, Math.round(playheadSeconds * fps));
        if (tile.kind === 'audio' && tile.role === 'sound') {
            await storyView.runEdit({ op: 'addVoice', media: tile.id, at: atFrame });
        } else if (tile.kind === 'audio') {
            await storyView.runEdit({ op: 'addMusic', media: tile.id, at: 0 });
        } else {
            await storyView.runEdit({ op: 'add', media: tile.id, index: -1 });
        }
    };

    const paintTiles = () => {
        renderTiles(tilesEl, tiles, {
            onOpenPicker: openPicker,
            onLoadSampleKit: loadSampleKit,
            onAddToStory: addTileToStory,
            onAddSampleMusic: loadSampleMusic,
        });
        syncEmptyOverlay();
    };

    const refreshIdeas = async ({ push = false } = {}) => {
        if (!engine || !ideasView) return;
        const ideas = await engine.call('ideas', 3);
        ideasView.setIdeas(Array.isArray(ideas) ? ideas : [], { push });
    };

    const handleFiles = async (fileList) => {
        if (!engine || !fileList || fileList.length === 0) return [];
        const added = [];
        ingestingCount++;
        if (!ingestLabel) ingestLabel = 'Reading media…';
        syncEmptyOverlay();
        try {
            await ingestFiles(Array.from(fileList), {
                engine,
                onTileUpdate: (tile) => {
                    if (!tiles.includes(tile)) tiles.push(tile);
                    if (tile.status === 'analysing') {
                        ingestLabel = `Analysing ${tile.name}…`;
                    } else if (tile.status === 'reading') {
                        ingestLabel = `Reading ${tile.name}…`;
                    }
                    paintTiles();
                },
                onEngineItem: (tile) => {
                    filesByPath.set(tile.path, tile.file);
                    added.push(tile);
                },
                onIdeasRefresh: () => refreshIdeas({ push: false }),
            });
        } finally {
            ingestingCount = Math.max(0, ingestingCount - 1);
            if (ingestingCount === 0 && !loadingSamples) ingestLabel = '';
            syncEmptyOverlay();
        }
        return added;
    };

    paintTiles();

    try {
        status.textContent = 'Starting engine…';
        engine = await Engine.start();
        const saved = readSavedPrefs();
        if (saved) await engine.call('setPreferences', saved);
        try {
            const loadedLooks = await engine.call('looks');
            if (Array.isArray(loadedLooks)) looksList = loadedLooks;
        } catch {
            looksList = [];
        }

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
            onSeek: setPlayhead,
            getThumbForPath,
            getLooks: () => looksList,
            onSequence: onSequenceUpdated,
            onStatus: (msg) => { status.textContent = msg; },
            addTitleBtn,
            splitBtn,
            undoBtn,
            redoBtn,
            zoomSlider,
        });
        ideasView = createIdeasView(ideasEl, {
            engine,
            getAudioItems: () => tiles.filter((t) => t.kind === 'audio' && t.role !== 'sound' && t.id),
            getThumbForPath,
            getFallbackThumbs,
            onPlay: (previewSeq, idea) => {
                previewingIdea = true;
                if (previewLabel) previewLabel.textContent = `Previewing: ${idea.title || idea.recipe}`;
                if (previewPill) previewPill.hidden = false;
                syncEmptyOverlay();
                player.load(previewSeq, filesByPath);
                player.seek(0);
                player.play();
                updateTimeUi();
                status.textContent = `Previewing: ${idea.title || idea.recipe}`;
            },
            onSequence: (seq) => {
                if (player) player.pause();
                playheadSeconds = 0;
                storyView.setSequence(seq);
                if (player) player.seek(0);
                updateTimeUi();
            },
            onPrefsChanged: writeSavedPrefs,
            onStatus: (msg) => { status.textContent = msg; },
        });

        initStarterPack({
            button: starterBtn,
            popover: starterPopover,
            starterBase,
            onPickMedia: async (m) => {
                try {
                    status.textContent = `Loading ${m.name}…`;
                    const resp = await fetch(new URL(m.file, starterBase));
                    if (!resp.ok) throw new Error(`Could not load ${m.name}`);
                    const blob = await resp.blob();
                    const file = new File([blob], baseName(m.file), { type: blob.type || 'audio/ogg' });
                    file.__montageRole = m.kind === 'sound' ? 'sound' : 'music';
                    const added = await handleFiles([file]);
                    const addedTile = added[0];
                    if (m.kind === 'sound' && addedTile?.id && (currentSequence?.rows?.story?.length || 0) > 0) {
                        const fps = currentSequence?.fps || 30;
                        await storyView.runEdit({ op: 'addVoice', media: addedTile.id, at: Math.max(0, Math.round(playheadSeconds * fps)) });
                        status.textContent = `Added ${m.name} at playhead`;
                    } else {
                        status.textContent = `Added ${m.name}`;
                    }
                } catch (err) {
                    status.textContent = err?.message || `Could not load ${m.name}`;
                }
            },
            onPickTitle: async (t) => {
                if (!storyView) return;
                const fps = currentSequence?.fps || 30;
                const at = Math.round(playheadSeconds * fps);
                await storyView.runEdit({
                    op: 'addStarterTitle',
                    at,
                    id: t.id,
                    name: t.name,
                    params: t.params || {},
                    strings: t.strings || {},
                });
                status.textContent = `Added title: ${t.name}`;
            },
            onStatus: (msg) => { status.textContent = msg; },
        });

        const seq = await engine.call('sequence');
        storyView.setSequence(seq);
        ideasView.setIdeas([]);
        window.__montageEngine = engine;
        window.__montageTiles = tiles;
        window.__montageIdeas = [];
        window.__montageReady = true;
        status.textContent = 'Ready';

        addBtn?.addEventListener('click', openPicker);
        welcomeChooseBtn?.addEventListener('click', openPicker);
        overlaySampleBtn?.addEventListener('click', loadSampleKit);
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

        saveProjectBtn?.addEventListener('click', async () => {
            if (!engine) return;
            try {
                const raw = await engine.call('exportProject');
                const json = typeof raw === 'string' ? raw : JSON.stringify(raw, null, 2);
                const blob = new Blob([json], { type: 'application/json' });
                triggerDownload(blob, 'Montage project.montage');
                status.textContent = 'Saved Montage project.montage';
            } catch (err) {
                status.textContent = err?.message || 'Could not save project file';
            }
        });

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
        status.title = err?.message || String(err);
        console.error(err);
    }
}

boot();
