// Simple mode story row editor: four rows, drag reorder, edge trim, split, delete, undo/redo, per-clip panel.

const ROW_DEFS = [
    { key: 'titles', label: 'Titles' },
    { key: 'story', label: 'Story' },
    { key: 'music', label: 'Music' },
    { key: 'voice', label: 'Voice' },
];

function isTypingTarget(el) {
    if (!el) return false;
    const tag = el.tagName;
    return tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT' || el.isContentEditable;
}

function baseName(p) {
    if (!p) return '';
    const idx = p.lastIndexOf('/');
    return idx >= 0 ? p.slice(idx + 1) : p;
}

function fmtSec(frames, fps) {
    const s = fps > 0 ? frames / fps : 0;
    return `${s.toFixed(1)} s`;
}

export function createStoryView(container, {
    engine,
    getPlayheadSeconds,
    onSequence,
    onStatus,
    splitBtn,
    undoBtn,
    redoBtn,
}) {
    let seq = null;
    let selectedId = null;
    let dragClip = null;

    const runEdit = async (action) => {
        try {
            const res = await engine.call('edit', JSON.stringify(action));
            if (res && res.ok !== false) {
                setSequence(res);
                return res;
            }
            onStatus?.(res?.error || 'Edit refused');
        } catch (err) {
            onStatus?.(err.message || 'Edit failed');
        }
        return null;
    };

    const runUndo = async () => {
        const res = await engine.call('undo');
        if (res && res.ok !== false) setSequence(res);
    };

    const runRedo = async () => {
        const res = await engine.call('redo');
        if (res && res.ok !== false) setSequence(res);
    };

    const findSelected = () => {
        if (!seq?.rows || !selectedId) return null;
        for (const r of ROW_DEFS) {
            const hit = (seq.rows[r.key] || []).find((c) => c.id === selectedId);
            if (hit) return { row: r.key, clip: hit };
        }
        return null;
    };

    const syncToolbar = () => {
        const hasStory = (seq?.rows?.story?.length || 0) > 0;
        if (splitBtn) splitBtn.disabled = !hasStory;
        if (undoBtn) undoBtn.disabled = !seq?.canUndo;
        if (redoBtn) redoBtn.disabled = !seq?.canRedo;
    };

    const renderInspector = (parent) => {
        const sel = findSelected();
        if (!sel) return;
        const { row, clip } = sel;
        const bar = document.createElement('div');
        bar.className = 'clip-inspector';
        bar.dataset.testid = 'clip-inspector';

        const title = document.createElement('span');
        title.className = 'inspector-title';
        title.textContent = row === 'titles' ? `Title: ${clip.text || ''}` : `${baseName(clip.path) || 'Clip'} (${fmtSec(clip.frames, seq.fps)})`;
        bar.appendChild(title);

        if (row === 'titles') {
            const label = document.createElement('label');
            label.textContent = 'Text ';
            const input = document.createElement('input');
            input.type = 'text';
            input.value = clip.text || '';
            input.setAttribute('aria-label', 'Title text');
            input.addEventListener('change', () => runEdit({ op: 'setText', clip: clip.id, text: input.value }));
            label.appendChild(input);
            bar.appendChild(label);
        }

        if (row === 'story' || row === 'music' || row === 'voice') {
            const volLabel = document.createElement('label');
            volLabel.textContent = `Volume ${Math.round(clip.volumeDb || 0)} dB `;
            const vol = document.createElement('input');
            vol.type = 'range';
            vol.min = '-48';
            vol.max = '12';
            vol.step = '1';
            vol.value = String(Math.round(clip.volumeDb || 0));
            vol.setAttribute('aria-label', 'Volume in decibels');
            vol.addEventListener('change', () => runEdit({ op: 'setVolume', clip: clip.id, db: Number(vol.value) }));
            volLabel.appendChild(vol);
            bar.appendChild(volLabel);
        }

        if (row === 'story') {
            const speedGroup = document.createElement('span');
            speedGroup.className = 'inspector-group';
            speedGroup.appendChild(document.createTextNode('Speed '));
            for (const sp of [0.5, 1, 2]) {
                const b = document.createElement('button');
                b.type = 'button';
                b.className = Math.abs((clip.speed || 1) - sp) < 0.05 ? 'is-active' : '';
                b.textContent = `${sp}x`;
                b.setAttribute('aria-label', `Speed ${sp} times`);
                b.addEventListener('click', () => runEdit({ op: 'setSpeed', clip: clip.id, speed: sp }));
                speedGroup.appendChild(b);
            }
            bar.appendChild(speedGroup);

            const fitBtn = document.createElement('button');
            fitBtn.type = 'button';
            fitBtn.textContent = clip.fill ? 'Fill' : 'Fit';
            fitBtn.setAttribute('aria-label', clip.fill ? 'Switch to fit' : 'Switch to fill');
            fitBtn.addEventListener('click', () => runEdit({ op: 'setFill', clip: clip.id, fill: !clip.fill }));
            bar.appendChild(fitBtn);

            const fadeInBtn = document.createElement('button');
            fadeInBtn.type = 'button';
            fadeInBtn.className = clip.fadeIn ? 'is-active' : '';
            fadeInBtn.textContent = 'Fade in';
            fadeInBtn.addEventListener('click', () => runEdit({ op: 'setFade', clip: clip.id, edge: 'in', on: !clip.fadeIn }));
            bar.appendChild(fadeInBtn);

            const fadeOutBtn = document.createElement('button');
            fadeOutBtn.type = 'button';
            fadeOutBtn.className = clip.fadeOut ? 'is-active' : '';
            fadeOutBtn.textContent = 'Fade out';
            fadeOutBtn.addEventListener('click', () => runEdit({ op: 'setFade', clip: clip.id, edge: 'out', on: !clip.fadeOut }));
            bar.appendChild(fadeOutBtn);

            const dissBtn = document.createElement('button');
            dissBtn.type = 'button';
            dissBtn.className = clip.dissolveAfter ? 'is-active' : '';
            dissBtn.textContent = clip.dissolveAfter ? 'Dissolve' : 'Cut';
            dissBtn.setAttribute('aria-label', clip.dissolveAfter ? 'Switch transition to cut' : 'Switch transition to dissolve');
            dissBtn.addEventListener('click', () => runEdit({ op: 'setDissolveAfter', clip: clip.id, on: !clip.dissolveAfter }));
            bar.appendChild(dissBtn);
        }

        const delBtn = document.createElement('button');
        delBtn.type = 'button';
        delBtn.className = 'danger';
        delBtn.textContent = 'Delete';
        delBtn.setAttribute('aria-label', 'Delete selected clip');
        delBtn.addEventListener('click', () => {
            const id = clip.id;
            selectedId = null;
            runEdit({ op: 'remove', clip: id });
        });
        bar.appendChild(delBtn);

        parent.appendChild(bar);
    };

    const render = () => {
        container.innerHTML = '';
        syncToolbar();
        if (!seq?.rows) return;

        const fps = seq.fps || 30;
        const totalFrames = Math.max(seq.frames || 0, fps * 10);
        const pxPerFrame = Math.max(0.25, Math.min(2.0, 900 / totalFrames));

        const topBar = document.createElement('div');
        topBar.className = 'story-actions';
        const addTitleBtn = document.createElement('button');
        addTitleBtn.type = 'button';
        addTitleBtn.dataset.testid = 'add-title-btn';
        addTitleBtn.textContent = 'Add title';
        addTitleBtn.setAttribute('aria-label', 'Add title at playhead');
        addTitleBtn.addEventListener('click', () => {
            const frame = Math.round((getPlayheadSeconds?.() || 0) * fps);
            runEdit({ op: 'addTitle', at: frame, text: 'Title' });
        });
        topBar.appendChild(addTitleBtn);
        container.appendChild(topBar);

        const anyClips = ROW_DEFS.some((r) => (seq.rows[r.key] || []).length > 0);
        if (!anyClips) {
            const p = document.createElement('p');
            p.className = 'empty-hint';
            p.textContent = 'Add media or choose Use this on an idea card.';
            container.appendChild(p);
            return;
        }

        for (const r of ROW_DEFS) {
            const clips = seq.rows[r.key] || [];
            const rowEl = document.createElement('div');
            rowEl.className = `story-row row-${r.key}`;
            rowEl.dataset.row = r.key;

            const label = document.createElement('div');
            label.className = 'story-row-label';
            label.textContent = r.label;
            rowEl.appendChild(label);

            const track = document.createElement('div');
            track.className = 'story-row-track';
            track.setAttribute('role', 'list');
            track.setAttribute('aria-label', `${r.label} row`);

            clips.forEach((clip, idx) => {
                const el = document.createElement('div');
                el.className = `story-clip clip-${r.key}${clip.id === selectedId ? ' is-selected' : ''}`;
                el.dataset.testid = 'story-clip';
                el.dataset.row = r.key;
                el.dataset.clipId = String(clip.id);
                el.dataset.index = String(idx);
                el.setAttribute('role', 'listitem');
                el.tabIndex = 0;
                el.draggable = true;

                const clipName = r.key === 'titles' ? (clip.text || 'Title') : (baseName(clip.path) || 'Clip');
                el.setAttribute('aria-label', `${r.label} clip: ${clipName}, ${fmtSec(clip.frames, fps)}`);
                el.style.minWidth = `${Math.max(58, Math.round(clip.frames * pxPerFrame))}px`;

                const inHandle = document.createElement('span');
                inHandle.className = 'trim-handle trim-in';
                inHandle.setAttribute('aria-hidden', 'true');
                const outHandle = document.createElement('span');
                outHandle.className = 'trim-handle trim-out';
                outHandle.setAttribute('aria-hidden', 'true');

                const wireTrim = (handle, edge) => {
                    handle.addEventListener('pointerdown', (ev) => {
                        ev.stopPropagation();
                        ev.preventDefault();
                        const startX = ev.clientX;
                        const onMove = () => {};
                        const onUp = (upEv) => {
                            window.removeEventListener('pointermove', onMove);
                            window.removeEventListener('pointerup', onUp);
                            const dx = upEv.clientX - startX;
                            const deltaFrames = Math.round(dx / pxPerFrame);
                            if (deltaFrames !== 0) {
                                runEdit({ op: 'trim', clip: clip.id, edge, delta: deltaFrames });
                            }
                        };
                        window.addEventListener('pointermove', onMove);
                        window.addEventListener('pointerup', onUp);
                    });
                };
                wireTrim(inHandle, 'in');
                wireTrim(outHandle, 'out');

                const text = document.createElement('span');
                text.className = 'clip-label';
                text.textContent = clipName;

                if (clip.fullModeWork) {
                    const badge = document.createElement('span');
                    badge.className = 'clip-badge';
                    badge.title = 'Edited in Full mode';
                    badge.textContent = 'Full';
                    el.appendChild(badge);
                }

                el.append(inHandle, text, outHandle);

                el.addEventListener('click', () => {
                    selectedId = clip.id;
                    render();
                });
                el.addEventListener('keydown', (ev) => {
                    if (ev.key === 'Enter' || ev.key === ' ') {
                        ev.preventDefault();
                        selectedId = clip.id;
                        render();
                    }
                });

                el.addEventListener('dragstart', (ev) => {
                    dragClip = { row: r.key, id: clip.id, index: idx };
                    ev.dataTransfer?.setData('text/plain', String(clip.id));
                    el.classList.add('is-dragging');
                });
                el.addEventListener('dragend', () => {
                    dragClip = null;
                    el.classList.remove('is-dragging');
                });
                el.addEventListener('dragover', (ev) => {
                    if (dragClip && dragClip.row === r.key) ev.preventDefault();
                });
                el.addEventListener('drop', (ev) => {
                    ev.preventDefault();
                    if (!dragClip || dragClip.row !== r.key || dragClip.id === clip.id) return;
                    const src = dragClip;
                    dragClip = null;
                    if (r.key === 'story') {
                        runEdit({ op: 'move', clip: src.id, index: idx });
                    } else {
                        runEdit({ op: 'swapOnRow', clip: src.id, other: clip.id });
                    }
                });

                track.appendChild(el);
            });

            rowEl.appendChild(track);
            container.appendChild(rowEl);
        }

        renderInspector(container);
    };

    const setSequence = (nextSeq) => {
        seq = nextSeq;
        if (selectedId && !findSelected()) selectedId = null;
        onSequence?.(seq);
        render();
    };

    const splitAtPlayhead = () => {
        if (!seq?.fps) return;
        const frame = Math.round((getPlayheadSeconds?.() || 0) * seq.fps);
        runEdit({ op: 'split', frame });
    };

    splitBtn?.addEventListener('click', splitAtPlayhead);
    undoBtn?.addEventListener('click', runUndo);
    redoBtn?.addEventListener('click', runRedo);

    window.addEventListener('keydown', (ev) => {
        if (isTypingTarget(ev.target)) return;
        const mod = ev.ctrlKey || ev.metaKey;
        if (mod && ev.key.toLowerCase() === 'z') {
            ev.preventDefault();
            if (ev.shiftKey) runRedo();
            else runUndo();
            return;
        }
        if (mod && ev.key.toLowerCase() === 'y') {
            ev.preventDefault();
            runRedo();
            return;
        }
        if (!mod && !ev.altKey && ev.key.toLowerCase() === 's') {
            if ((seq?.rows?.story?.length || 0) > 0) {
                ev.preventDefault();
                splitAtPlayhead();
            }
            return;
        }
        if ((ev.key === 'Delete' || ev.key === 'Backspace') && selectedId) {
            ev.preventDefault();
            const id = selectedId;
            selectedId = null;
            runEdit({ op: 'remove', clip: id });
        }
    });

    return {
        setSequence,
        getSequence: () => seq,
        runEdit,
        runUndo,
        runRedo,
        selectClip: (id) => {
            selectedId = id;
            render();
        },
        render,
    };
}
