// Simple mode story row editor: time-scaled ruler, playhead, filmstrip clips, drag reorder/move/swap,
// live trim handles, and right-hand studio inspector (placed AFTER timeline in DOM order for keyboard Tab flow).
import { iconEl } from './icons.js';

const ROW_DEFS = [
    { key: 'titles', label: 'Titles' },
    { key: 'story', label: 'Story' },
    { key: 'music', label: 'Music' },
    { key: 'voice', label: 'Voice' },
];

const LABEL_COL_W = 64;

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

function fmtTick(sec) {
    const s = Math.max(0, Math.round(sec));
    return `${Math.floor(s / 60)}:${String(s % 60).padStart(2, '0')}`;
}

export function syncSliderVars(slider) {
    if (!slider) return;
    const min = Number(slider.min || 0);
    const max = Number(slider.max || 0);
    const val = Number(slider.value || 0);
    const pct = max > min ? Math.max(0, Math.min(100, ((val - min) / (max - min)) * 100)) : 0;
    slider.style.setProperty('--fill-percent', `${pct.toFixed(2)}%`);
}

export function createStoryView(container, {
    engine,
    getPlayheadSeconds,
    onSeek,
    getThumbForPath,
    getLooks,
    onSequence,
    onStatus,
    addTitleBtn,
    splitBtn,
    undoBtn,
    redoBtn,
    zoomSlider,
}) {
    let seq = null;
    let selectedId = null;
    let dragClip = null;
    let zoomFactor = 1.0;
    let lastPxPerFrame = 1.0;
    let playheadEl = null;
    let playheadSec = 0;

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

    const applyPlayheadTransform = () => {
        if (!playheadEl || !seq?.fps) return;
        const x = LABEL_COL_W + Math.round(playheadSec * seq.fps * lastPxPerFrame);
        playheadEl.style.transform = `translateX(${x}px)`;
    };

    const renderInspector = (parent) => {
        const pane = document.createElement('aside');
        pane.className = 'story-inspector-pane';
        pane.setAttribute('aria-label', 'Clip settings');

        const sel = findSelected();
        if (!sel) {
            const note = document.createElement('p');
            note.className = 'inspector-empty';
            note.textContent = 'Pick a clip in the story row to change it';
            pane.appendChild(note);
            parent.appendChild(pane);
            return;
        }

        const { row, clip } = sel;
        const bar = document.createElement('div');
        bar.className = 'clip-inspector';
        bar.dataset.testid = 'clip-inspector';

        const head = document.createElement('div');
        head.className = 'inspector-head';
        const title = document.createElement('span');
        title.className = 'inspector-title';
        const fmtTitleLine = (s) => (s || 'Title').replace(/\s*\n+\s*/g, ' · ');
        title.textContent = row === 'titles' ? fmtTitleLine(clip.text) : (clip.name || baseName(clip.path) || 'Clip');
        const dur = document.createElement('span');
        dur.className = 'inspector-dur';
        dur.textContent = fmtSec(clip.frames, seq.fps);
        head.append(title, dur);
        bar.appendChild(head);

        if (row === 'titles') {
            const label = document.createElement('label');
            label.className = 'inspector-field inspector-textarea-field';
            const span = document.createElement('span');
            span.textContent = 'Text';
            const input = document.createElement('textarea');
            input.rows = 2;
            input.className = 'inspector-textarea';
            input.dataset.testid = 'title-text-input';
            input.value = clip.text || '';
            input.setAttribute('aria-label', 'Title text');
            const commit = () => runEdit({ op: 'setText', clip: clip.id, text: input.value });
            input.addEventListener('change', commit);
            input.addEventListener('keydown', (ev) => {
                if ((ev.ctrlKey || ev.metaKey) && ev.key === 'Enter') {
                    ev.preventDefault();
                    commit();
                }
            });
            label.append(span, input);
            bar.appendChild(label);
        }

        if (row === 'story') {
            const looks = getLooks?.() || [];
            const lookLabel = document.createElement('label');
            lookLabel.className = 'inspector-field';
            const lSpan = document.createElement('span');
            lSpan.textContent = 'Look';
            const selLook = document.createElement('select');
            selLook.dataset.testid = 'clip-look-select';
            selLook.setAttribute('aria-label', 'Clip look');
            const noneOpt = document.createElement('option');
            noneOpt.value = '';
            noneOpt.textContent = 'None';
            selLook.appendChild(noneOpt);
            for (const l of looks) {
                const opt = document.createElement('option');
                opt.value = l.id;
                opt.textContent = l.name;
                selLook.appendChild(opt);
            }
            selLook.value = clip.look || '';
            selLook.addEventListener('change', () => runEdit({ op: 'setLook', clip: clip.id, look: selLook.value }));
            lookLabel.append(lSpan, selLook);
            bar.appendChild(lookLabel);
        }

        if (row === 'story' || row === 'music' || row === 'voice') {
            const volLabel = document.createElement('label');
            volLabel.className = 'inspector-field inspector-slider-field';
            const top = document.createElement('span');
            top.className = 'inspector-field-top';
            const nameSpan = document.createElement('span');
            nameSpan.textContent = 'Volume';
            const valSpan = document.createElement('span');
            valSpan.className = 'inspector-value';
            const currentDb = Math.round(clip.volumeDb || 0);
            valSpan.textContent = `${currentDb > 0 ? '+' : ''}${currentDb} dB`;
            top.append(nameSpan, valSpan);

            const vol = document.createElement('input');
            vol.type = 'range';
            vol.className = 'studio-range';
            vol.min = '-48';
            vol.max = '12';
            vol.step = '1';
            vol.value = String(currentDb);
            vol.setAttribute('aria-label', 'Volume in decibels');
            syncSliderVars(vol);
            vol.addEventListener('input', () => {
                const db = Number(vol.value);
                valSpan.textContent = `${db > 0 ? '+' : ''}${db} dB`;
                vol.setAttribute('aria-valuetext', `${db} decibels`);
                syncSliderVars(vol);
            });
            vol.addEventListener('change', () => runEdit({ op: 'setVolume', clip: clip.id, db: Number(vol.value) }));
            volLabel.append(top, vol);
            bar.appendChild(volLabel);
        }

        if (row === 'story') {
            const speedRow = document.createElement('div');
            speedRow.className = 'inspector-button-row';
            const speedLabel = document.createElement('span');
            speedLabel.className = 'inspector-row-label';
            speedLabel.textContent = 'Speed';
            const speedGroup = document.createElement('span');
            speedGroup.className = 'inspector-segmented';
            for (const sp of [0.5, 1, 2]) {
                const b = document.createElement('button');
                b.type = 'button';
                b.className = Math.abs((clip.speed || 1) - sp) < 0.05 ? 'is-active' : '';
                b.textContent = `${sp}×`;
                b.setAttribute('aria-label', `Speed ${sp} times`);
                b.addEventListener('click', () => runEdit({ op: 'setSpeed', clip: clip.id, speed: sp }));
                speedGroup.appendChild(b);
            }
            speedRow.append(speedLabel, speedGroup);
            bar.appendChild(speedRow);

            const toggles = document.createElement('div');
            toggles.className = 'inspector-chip-row';

            const fitBtn = document.createElement('button');
            fitBtn.type = 'button';
            fitBtn.className = clip.fill ? 'is-active' : '';
            fitBtn.textContent = clip.fill ? 'Fill' : 'Fit';
            fitBtn.setAttribute('aria-label', clip.fill ? 'Switch to fit' : 'Switch to fill');
            fitBtn.addEventListener('click', () => runEdit({ op: 'setFill', clip: clip.id, fill: !clip.fill }));
            toggles.appendChild(fitBtn);

            const fadeInBtn = document.createElement('button');
            fadeInBtn.type = 'button';
            fadeInBtn.className = clip.fadeIn ? 'is-active' : '';
            fadeInBtn.textContent = 'Fade in';
            fadeInBtn.disabled = !clip.openIn && !clip.fadeIn;
            fadeInBtn.addEventListener('click', () => runEdit({ op: 'setFade', clip: clip.id, edge: 'in', on: !clip.fadeIn }));
            toggles.appendChild(fadeInBtn);

            const fadeOutBtn = document.createElement('button');
            fadeOutBtn.type = 'button';
            fadeOutBtn.className = clip.fadeOut ? 'is-active' : '';
            fadeOutBtn.textContent = 'Fade out';
            fadeOutBtn.disabled = !clip.openOut && !clip.fadeOut;
            fadeOutBtn.addEventListener('click', () => runEdit({ op: 'setFade', clip: clip.id, edge: 'out', on: !clip.fadeOut }));
            toggles.appendChild(fadeOutBtn);

            const dissBtn = document.createElement('button');
            dissBtn.type = 'button';
            dissBtn.className = clip.dissolveAfter ? 'is-active' : '';
            dissBtn.textContent = clip.dissolveAfter ? 'Dissolve' : 'Cut';
            dissBtn.setAttribute('aria-label', clip.dissolveAfter ? 'Switch transition to cut' : 'Switch transition to dissolve');
            dissBtn.addEventListener('click', () => runEdit({ op: 'setDissolveAfter', clip: clip.id, on: !clip.dissolveAfter }));
            toggles.appendChild(dissBtn);

            bar.appendChild(toggles);
        }

        const delBtn = document.createElement('button');
        delBtn.type = 'button';
        delBtn.className = 'danger inspector-delete';
        delBtn.append(iconEl('trash'), document.createTextNode('Delete clip'));
        delBtn.setAttribute('aria-label', 'Delete selected clip');
        delBtn.addEventListener('click', () => {
            const id = clip.id;
            selectedId = null;
            runEdit({ op: 'remove', clip: id });
        });
        bar.appendChild(delBtn);

        pane.appendChild(bar);
        parent.appendChild(pane);
    };

    const render = () => {
        container.innerHTML = '';
        playheadEl = null;
        syncToolbar();
        if (!seq?.rows) return;

        const fps = seq.fps || 30;
        const seqFrames = Math.max(seq.frames || 0, fps * 10);
        const scrollAvail = Math.max(520, (container.clientWidth || 960) - 290);
        const basePpf = Math.max(0.25, Math.min(2.2, scrollAvail / seqFrames));
        const pxPerFrame = Math.max(0.18, Math.min(5.0, basePpf * zoomFactor));
        lastPxPerFrame = pxPerFrame;
        const timelinePx = Math.max(scrollAvail, Math.ceil(seqFrames * pxPerFrame) + 80);

        const shell = document.createElement('div');
        shell.className = 'story-shell';

        const leftPane = document.createElement('div');
        leftPane.className = 'story-timeline-pane';

        const scroll = document.createElement('div');
        scroll.className = 'story-timeline-scroll';

        const inner = document.createElement('div');
        inner.className = 'story-timeline-inner';
        inner.style.width = `${LABEL_COL_W + timelinePx}px`;

        // Time ruler (click or drag to scrub playhead)
        const rulerRow = document.createElement('div');
        rulerRow.className = 'story-ruler-row';
        const rulerCorner = document.createElement('div');
        rulerCorner.className = 'story-row-label ruler-corner';
        const rulerTrack = document.createElement('div');
        rulerTrack.className = 'story-ruler-track';
        rulerTrack.style.width = `${timelinePx}px`;
        const totalSec = timelinePx / (pxPerFrame * fps);
        const stepSec = pxPerFrame * fps >= 90 ? 1 : (pxPerFrame * fps >= 36 ? 2 : (pxPerFrame * fps >= 14 ? 5 : 10));
        for (let s = 0; s <= Math.ceil(totalSec); s += stepSec) {
            const tick = document.createElement('span');
            tick.className = 'ruler-tick';
            tick.style.left = `${Math.round(s * fps * pxPerFrame)}px`;
            tick.textContent = fmtTick(s);
            rulerTrack.appendChild(tick);
        }
        const scrubFromEvent = (ev) => {
            const rect = rulerTrack.getBoundingClientRect();
            const px = Math.max(0, ev.clientX - rect.left);
            const sec = px / (pxPerFrame * fps);
            playheadSec = sec;
            applyPlayheadTransform();
            onSeek?.(sec);
        };
        rulerTrack.addEventListener('pointerdown', (ev) => {
            ev.preventDefault();
            scrubFromEvent(ev);
            const onMove = (m) => scrubFromEvent(m);
            const onUp = () => {
                window.removeEventListener('pointermove', onMove);
                window.removeEventListener('pointerup', onUp);
            };
            window.addEventListener('pointermove', onMove);
            window.addEventListener('pointerup', onUp);
        });
        rulerRow.append(rulerCorner, rulerTrack);
        inner.appendChild(rulerRow);

        const hasMediaPayload = (ev) => Array.from(ev.dataTransfer?.types || []).includes('application/x-montage-media');
        const readMediaPayload = (ev) => {
            try {
                const raw = ev.dataTransfer?.getData('application/x-montage-media');
                return raw ? JSON.parse(raw) : null;
            } catch {
                return null;
            }
        };
        const selectClipAndReveal = (clip, rowKey) => {
            selectedId = clip.id;
            if (seq?.fps > 0 && (rowKey === 'story' || rowKey === 'titles')) {
                const cur = getPlayheadSeconds?.() || 0;
                const startSec = (clip.start || 0) / seq.fps;
                const durSec = (clip.frames || 0) / seq.fps;
                const endSec = startSec + durSec;
                if (cur < startSec || cur >= endSec - 0.001) {
                    const offset = rowKey === 'titles'
                        ? Math.min(durSec * 0.5, Math.max(0.35, clip.animInSec || 0.5))
                        : (clip.fadeIn ? Math.min(durSec * 0.5, 0.5) : 0.001);
                    playheadSec = startSec + offset;
                    onSeek?.(playheadSec);
                }
            }
            render();
        };
        const clearDropHighlights = () => {
            inner.querySelectorAll('.story-row-track.is-drop-target').forEach((el) => {
                el.classList.remove('is-drop-target');
            });
        };

        const anyClips = ROW_DEFS.some((r) => (seq.rows[r.key] || []).length > 0);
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
            track.className = `story-row-track track-${r.key}`;
            track.style.width = `${timelinePx}px`;
            track.setAttribute('role', 'list');
            track.setAttribute('aria-label', `${r.label} row`);

            track.addEventListener('dragover', (ev) => {
                if (dragClip || !hasMediaPayload(ev)) return;
                ev.preventDefault();
                if (ev.dataTransfer) ev.dataTransfer.dropEffect = 'copy';
                track.classList.add('is-drop-target');
            });
            track.addEventListener('dragleave', (ev) => {
                if (!track.contains(ev.relatedTarget)) track.classList.remove('is-drop-target');
            });
            track.addEventListener('drop', (ev) => {
                if (dragClip || !hasMediaPayload(ev)) return;
                ev.preventDefault();
                clearDropHighlights();
                const payload = readMediaPayload(ev);
                if (!payload?.id) return;
                const rect = track.getBoundingClientRect();
                const dropFrame = Math.max(0, Math.round((ev.clientX - rect.left) / pxPerFrame));
                if (payload.kind === 'audio') {
                    if (r.key === 'voice' || (r.key === 'story' && payload.role === 'sound')) {
                        runEdit({ op: 'addVoice', media: payload.id, at: dropFrame });
                    } else {
                        runEdit({ op: 'addMusic', media: payload.id, at: payload.role === 'sound' ? dropFrame : 0 });
                    }
                    return;
                }
                const storyClips = seq.rows.story || [];
                let index = -1;
                for (let i = 0; i < storyClips.length; i++) {
                    const mid = (storyClips[i].start || 0) + (storyClips[i].frames || 0) / 2;
                    if (dropFrame < mid) {
                        index = i;
                        break;
                    }
                }
                runEdit({ op: 'add', media: payload.id, index });
            });

            if (r.key === 'story' && !anyClips) {
                const hint = document.createElement('span');
                hint.className = 'track-empty-hint';
                hint.textContent = 'Drag media here or choose Use this on an idea card';
                track.appendChild(hint);
            }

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

                const clipName = r.key === 'titles'
                    ? (clip.text || 'Title').replace(/\s*\n+\s*/g, ' · ')
                    : (clip.name || baseName(clip.path) || 'Clip');
                el.setAttribute('aria-label', `${r.label} clip: ${clipName}, ${fmtSec(clip.frames, fps)}`);

                const clipLeft = Math.round((clip.start || 0) * pxPerFrame);
                const clipW = Math.max(44, Math.round(clip.frames * pxPerFrame));
                el.style.left = `${clipLeft}px`;
                el.style.width = `${clipW}px`;

                if (r.key === 'story' && clip.path) {
                    const thumb = getThumbForPath?.(clip.path);
                    if (thumb) {
                        el.classList.add('has-thumb');
                        el.style.backgroundImage = `url("${thumb}")`;
                    }
                }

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
                        const origLeft = clipLeft;
                        const origW = clipW;
                        const onMove = (m) => {
                            const dx = m.clientX - startX;
                            if (edge === 'out') {
                                el.style.width = `${Math.max(24, origW + dx)}px`;
                            } else {
                                const clamped = Math.min(dx, origW - 24);
                                el.style.left = `${Math.max(0, origLeft + clamped)}px`;
                                el.style.width = `${Math.max(24, origW - clamped)}px`;
                            }
                        };
                        const onUp = (upEv) => {
                            window.removeEventListener('pointermove', onMove);
                            window.removeEventListener('pointerup', onUp);
                            const dx = upEv.clientX - startX;
                            const deltaFrames = Math.round(dx / pxPerFrame);
                            if (deltaFrames !== 0) {
                                runEdit({ op: 'trim', clip: clip.id, edge, delta: deltaFrames });
                            } else {
                                el.style.left = `${origLeft}px`;
                                el.style.width = `${origW}px`;
                            }
                        };
                        window.addEventListener('pointermove', onMove);
                        window.addEventListener('pointerup', onUp);
                    });
                };
                wireTrim(inHandle, 'in');
                wireTrim(outHandle, 'out');

                const caption = document.createElement('div');
                caption.className = 'clip-caption';
                const text = document.createElement('span');
                text.className = 'clip-label';
                text.textContent = clipName;
                caption.appendChild(text);

                const badges = document.createElement('div');
                badges.className = 'clip-badges';
                if (clip.fullModeWork) {
                    const badge = document.createElement('span');
                    badge.className = 'clip-badge is-full';
                    badge.title = 'Edited in Full mode';
                    badge.textContent = 'Full';
                    badges.appendChild(badge);
                }
                if (r.key === 'story' && clip.look) {
                    const badge = document.createElement('span');
                    badge.className = 'clip-badge';
                    badge.textContent = clip.look === 'black_white' ? 'B&W' : clip.look;
                    badges.appendChild(badge);
                }
                if (r.key === 'story' && clip.speed && Math.abs(clip.speed - 1) > 0.05) {
                    const badge = document.createElement('span');
                    badge.className = 'clip-badge';
                    badge.textContent = `${clip.speed}×`;
                    badges.appendChild(badge);
                }
                if (clip.dissolveAfter && r.key === 'story') {
                    const join = document.createElement('span');
                    join.className = 'clip-dissolve-mark';
                    join.title = 'Dissolves into next clip';
                    join.setAttribute('aria-hidden', 'true');
                    el.appendChild(join);
                }

                el.append(inHandle, caption, outHandle);
                if (badges.childElementCount > 0) el.appendChild(badges);

                el.addEventListener('click', () => selectClipAndReveal(clip, r.key));
                el.addEventListener('keydown', (ev) => {
                    if (ev.key === 'Enter' || ev.key === ' ') {
                        ev.preventDefault();
                        selectClipAndReveal(clip, r.key);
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
                    if (!dragClip && hasMediaPayload(ev)) return; // bubble up to track drop handler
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
            inner.appendChild(rowEl);
        }

        // Full-height red playhead line
        playheadEl = document.createElement('div');
        playheadEl.className = 'story-playhead';
        playheadEl.dataset.testid = 'story-playhead';
        playheadEl.setAttribute('aria-hidden', 'true');
        playheadSec = getPlayheadSeconds?.() || 0;
        applyPlayheadTransform();
        inner.appendChild(playheadEl);

        scroll.appendChild(inner);
        leftPane.appendChild(scroll);
        shell.appendChild(leftPane);

        // Inspector sits AFTER timeline in DOM order so keyboard Tab hits story clips before inspector fields.
        renderInspector(shell);
        container.appendChild(shell);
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

    const addTitleAtPlayhead = () => {
        if (!seq?.fps) return;
        const frame = Math.round((getPlayheadSeconds?.() || 0) * seq.fps);
        runEdit({ op: 'addTitle', at: frame, text: 'Title' });
    };

    addTitleBtn?.addEventListener('click', addTitleAtPlayhead);
    splitBtn?.addEventListener('click', splitAtPlayhead);
    undoBtn?.addEventListener('click', runUndo);
    redoBtn?.addEventListener('click', runRedo);

    if (zoomSlider) {
        syncSliderVars(zoomSlider);
        zoomSlider.addEventListener('input', () => {
            zoomFactor = Math.max(0.5, Math.min(4, Number(zoomSlider.value) || 1));
            syncSliderVars(zoomSlider);
            render();
        });
    }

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
        setPlayheadSeconds(sec) {
            playheadSec = Math.max(0, Number(sec) || 0);
            applyPlayheadTransform();
        },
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
