// Simple mode idea cards: thumbnail filmstrips, metadata chips, Play, Use this, Not this, Adjust, and history nav.
import { iconEl } from './icons.js';

const REASONS = [
    { value: 1, label: 'Too long' },
    { value: 2, label: 'Wrong music' },
    { value: 4, label: 'A bit dull' },
    { value: 8, label: 'Wrong people or moments' },
];

const SHAPE_TO_KEY = {
    Widescreen: 'widescreen',
    Phone: 'vertical',
    Square: 'square',
    widescreen: 'widescreen',
    vertical: 'vertical',
    square: 'square',
};

const PACE_TO_KEY = {
    Calm: 'calm',
    Steady: 'steady',
    Lively: 'lively',
    calm: 'calm',
    steady: 'steady',
    lively: 'lively',
};

const ORDER_TO_KEY = {
    'In the order shot': 'as-shot',
    'Strongest first': 'strongest-first',
    'As said': 'as-said',
    'as-shot': 'as-shot',
    'strongest-first': 'strongest-first',
    'as-said': 'as-said',
};

export function createIdeasView(container, {
    engine,
    getAudioItems,
    getThumbForPath,
    getFallbackThumbs,
    onPlay,
    onSequence,
    onPrefsChanged,
    onStatus,
}) {
    let snapshots = [];
    let historyIndex = -1;
    let current = [];
    let openDismissKey = null;
    let openAdjustKey = null;
    let playingKey = null;

    const persistPrefs = async () => {
        const prefs = await engine.call('preferences');
        if (prefs) onPrefsChanged?.(JSON.stringify(prefs));
    };

    const pushHistory = (cards) => {
        const copy = cards.map((c) => ({ ...c }));
        if (historyIndex < snapshots.length - 1) {
            snapshots = snapshots.slice(0, historyIndex + 1);
        }
        snapshots.push(copy);
        if (snapshots.length > 20) snapshots.shift();
        historyIndex = snapshots.length - 1;
    };

    const makeChip = (text, extraClass = '') => {
        const chip = document.createElement('span');
        chip.className = 'idea-chip' + (extraClass ? ` ${extraClass}` : '');
        chip.textContent = text;
        return chip;
    };

    const render = () => {
        container.innerHTML = '';
        window.__montageIdeas = current;

        if (snapshots.length > 1) {
            const nav = document.createElement('div');
            nav.className = 'ideas-history-nav';
            const prev = document.createElement('button');
            prev.type = 'button';
            prev.append(iconEl('prev'), document.createTextNode('Prev'));
            prev.setAttribute('aria-label', 'Previous ideas');
            prev.disabled = historyIndex <= 0;
            prev.addEventListener('click', () => stepHistory(-1));

            const counter = document.createElement('span');
            counter.className = 'ideas-history-count';
            counter.textContent = `${historyIndex + 1} of ${snapshots.length}`;

            const next = document.createElement('button');
            next.type = 'button';
            next.append(document.createTextNode('Next'), iconEl('next'));
            next.setAttribute('aria-label', 'Next ideas');
            next.disabled = historyIndex >= snapshots.length - 1;
            next.addEventListener('click', () => stepHistory(1));

            nav.append(prev, counter, next);
            container.appendChild(nav);
        }

        if (!current || current.length === 0) {
            const empty = document.createElement('div');
            empty.className = 'ideas-empty';
            const heading = document.createElement('p');
            heading.className = 'ideas-empty-title';
            heading.textContent = 'Ready when your clips are';
            const desc = document.createElement('p');
            desc.className = 'empty-hint';
            desc.textContent = 'Add clips or try the sample kit to get up to three whole-edit ideas built by Montage\'s own C++ engine.';
            empty.append(heading, desc);
            container.appendChild(empty);
            return;
        }

        for (const idea of current) {
            const card = document.createElement('article');
            card.className = 'idea-card' + (playingKey === idea.key ? ' is-playing' : '');
            card.dataset.testid = 'idea-card';
            card.dataset.key = idea.key;

            const top = document.createElement('div');
            top.className = 'idea-card-head';
            const h3 = document.createElement('h3');
            h3.textContent = idea.title || idea.recipe;
            top.appendChild(h3);
            if (playingKey === idea.key) {
                top.appendChild(makeChip('Previewing', 'is-live'));
            }

            const why = document.createElement('p');
            why.className = 'idea-why';
            why.textContent = idea.why || '';

            // Real thumbnail filmstrip matching desktop Simple mode
            const rawPaths = Array.isArray(idea.mediaPaths) ? idea.mediaPaths : [];
            let thumbs = rawPaths.map((p) => getThumbForPath?.(p)).filter(Boolean);
            if (thumbs.length === 0 && getFallbackThumbs) {
                thumbs = (getFallbackThumbs() || []).filter(Boolean).slice(0, 6);
            }
            const strip = document.createElement('div');
            strip.className = 'idea-strip';
            strip.dataset.testid = 'idea-strip';
            if (thumbs.length > 0) {
                for (const src of thumbs.slice(0, 6)) {
                    const img = document.createElement('img');
                    img.src = src;
                    img.alt = '';
                    img.loading = 'lazy';
                    strip.appendChild(img);
                }
            } else {
                const ph = document.createElement('div');
                ph.className = 'idea-strip-placeholder';
                ph.textContent = 'Preview edit';
                strip.appendChild(ph);
            }

            const meta = document.createElement('div');
            meta.className = 'idea-meta';
            meta.appendChild(makeChip(`${Math.max(1, Math.round(idea.seconds || 0))} s`));
            if (idea.shape) meta.appendChild(makeChip(idea.shape));
            if (idea.pace) meta.appendChild(makeChip(idea.pace));
            if (idea.hasMusic || idea.music > 0) meta.appendChild(makeChip('Music', 'is-audio'));
            if (idea.hasTitle) meta.appendChild(makeChip('Title', 'is-title'));

            const actions = document.createElement('div');
            actions.className = 'idea-actions';

            const playBtn = document.createElement('button');
            playBtn.type = 'button';
            playBtn.dataset.testid = 'idea-play';
            playBtn.append(iconEl('play'), document.createTextNode('Play'));
            playBtn.setAttribute('aria-label', `Play idea: ${h3.textContent}`);
            playBtn.addEventListener('click', async () => {
                try {
                    const preview = await engine.call('previewIdea', idea.key);
                    if (preview && preview.ok !== false) {
                        playingKey = idea.key;
                        window.__montagePreview = preview;
                        onPlay?.(preview, idea);
                        render();
                    } else {
                        onStatus?.(preview?.error || 'Could not preview idea');
                    }
                } catch (err) {
                    onStatus?.(err.message || 'Could not preview idea');
                }
            });

            const useBtn = document.createElement('button');
            useBtn.type = 'button';
            useBtn.className = 'primary';
            useBtn.dataset.testid = 'idea-use';
            useBtn.textContent = 'Use this';
            useBtn.setAttribute('aria-label', `Use idea: ${h3.textContent}`);
            useBtn.addEventListener('click', async () => {
                try {
                    const seq = await engine.call('useIdea', idea.key);
                    if (seq && seq.ok !== false) {
                        playingKey = null;
                        onSequence?.(seq);
                        await persistPrefs();
                        try {
                            const followUp = await engine.call('ideas', 3);
                            if (Array.isArray(followUp) && followUp.length > 0) {
                                current = followUp.map((c) => ({ ...c }));
                                openDismissKey = null;
                                openAdjustKey = null;
                                pushHistory(current);
                            }
                        } catch {
                            // Keep existing cards if follow-up refresh fails.
                        }
                        onStatus?.(`Using: ${h3.textContent}`);
                        render();
                    } else {
                        onStatus?.(seq?.error || 'Could not apply idea');
                    }
                } catch (err) {
                    onStatus?.(err.message || 'Could not apply idea');
                }
            });

            const notBtn = document.createElement('button');
            notBtn.type = 'button';
            notBtn.dataset.testid = 'idea-not-this';
            notBtn.textContent = 'Not this';
            notBtn.setAttribute('aria-label', `Not this idea: ${h3.textContent}`);
            notBtn.setAttribute('aria-expanded', String(openDismissKey === idea.key));
            notBtn.addEventListener('click', () => {
                openDismissKey = openDismissKey === idea.key ? null : idea.key;
                openAdjustKey = null;
                render();
            });

            const adjustBtn = document.createElement('button');
            adjustBtn.type = 'button';
            adjustBtn.dataset.testid = 'idea-adjust';
            adjustBtn.textContent = 'Adjust';
            adjustBtn.setAttribute('aria-label', `Adjust idea: ${h3.textContent}`);
            adjustBtn.setAttribute('aria-expanded', String(openAdjustKey === idea.key));
            adjustBtn.addEventListener('click', () => {
                openAdjustKey = openAdjustKey === idea.key ? null : idea.key;
                openDismissKey = null;
                render();
            });

            actions.append(playBtn, useBtn, notBtn, adjustBtn);
            card.append(top, why, strip, meta, actions);

            if (openDismissKey === idea.key) {
                const box = document.createElement('div');
                box.className = 'idea-drawer';
                const prompt = document.createElement('p');
                prompt.className = 'idea-drawer-title';
                prompt.textContent = 'Why not this one?';
                box.appendChild(prompt);
                const checks = [];
                for (const r of REASONS) {
                    const label = document.createElement('label');
                    label.className = 'idea-check';
                    const input = document.createElement('input');
                    input.type = 'checkbox';
                    input.name = 'reason';
                    input.value = String(r.value);
                    label.append(input, document.createTextNode(' ' + r.label));
                    checks.push(input);
                    box.appendChild(label);
                }
                const row = document.createElement('div');
                row.className = 'idea-actions';
                const confirm = document.createElement('button');
                confirm.type = 'button';
                confirm.className = 'primary';
                confirm.dataset.testid = 'idea-dismiss-confirm';
                confirm.textContent = 'Show another';
                confirm.addEventListener('click', async () => {
                    let mask = 0;
                    for (const cb of checks) {
                        if (cb.checked) mask |= Number(cb.value);
                    }
                    const otherKeys = current.filter((c) => c.key !== idea.key).map((c) => c.key);
                    const res = await engine.call('dismissIdea', idea.key, mask);
                    if (res && res.ok === false) {
                        onStatus?.(res.error || 'Could not dismiss idea');
                        return;
                    }
                    await persistPrefs();
                    const replacement = await engine.call('nextIdea', JSON.stringify(otherKeys));
                    const idx = current.findIndex((c) => c.key === idea.key);
                    if (idx >= 0) {
                        if (replacement && replacement.key) current.splice(idx, 1, replacement);
                        else current.splice(idx, 1);
                    }
                    if (playingKey === idea.key) playingKey = null;
                    openDismissKey = null;
                    pushHistory(current);
                    render();
                });
                const cancel = document.createElement('button');
                cancel.type = 'button';
                cancel.textContent = 'Cancel';
                cancel.addEventListener('click', () => {
                    openDismissKey = null;
                    render();
                });
                row.append(confirm, cancel);
                box.appendChild(row);
                card.appendChild(box);
            }

            if (openAdjustKey === idea.key) {
                const form = document.createElement('form');
                form.className = 'idea-drawer idea-adjust-form';

                const lenLabel = document.createElement('label');
                lenLabel.textContent = 'Length (s)';
                const lenInput = document.createElement('input');
                lenInput.type = 'number';
                lenInput.min = '3';
                lenInput.max = '600';
                lenInput.step = '1';
                lenInput.value = String(Math.max(3, Math.round(idea.seconds || 30)));
                lenLabel.appendChild(lenInput);

                const makeSelect = (labelText, options, value) => {
                    const l = document.createElement('label');
                    l.textContent = labelText;
                    const s = document.createElement('select');
                    for (const [val, txt] of options) {
                        const opt = document.createElement('option');
                        opt.value = val;
                        opt.textContent = txt;
                        if (String(val) === String(value)) opt.selected = true;
                        s.appendChild(opt);
                    }
                    l.appendChild(s);
                    return { label: l, select: s };
                };

                const shapeSel = makeSelect('Shape', [
                    ['widescreen', 'Widescreen'],
                    ['vertical', 'Phone'],
                    ['square', 'Square'],
                ], SHAPE_TO_KEY[idea.shape] || 'widescreen');

                const paceSel = makeSelect('Pace', [
                    ['calm', 'Calm'],
                    ['steady', 'Steady'],
                    ['lively', 'Lively'],
                ], PACE_TO_KEY[idea.pace] || 'steady');

                const orderSel = makeSelect('Order', [
                    ['as-shot', 'In the order shot'],
                    ['strongest-first', 'Strongest first'],
                    ['as-said', 'As said'],
                ], ORDER_TO_KEY[idea.order] || 'as-shot');

                const audioItems = getAudioItems?.() || [];
                const musicOpts = [['0', 'No music']];
                for (const item of audioItems) {
                    musicOpts.push([String(item.id), item.name]);
                }
                const musicSel = makeSelect('Music', musicOpts, String(idea.music || 0));

                const row = document.createElement('div');
                row.className = 'idea-actions';
                const apply = document.createElement('button');
                apply.type = 'submit';
                apply.className = 'primary';
                apply.dataset.testid = 'idea-adjust-apply';
                apply.textContent = 'Apply';
                const cancel = document.createElement('button');
                cancel.type = 'button';
                cancel.textContent = 'Cancel';
                cancel.addEventListener('click', () => {
                    openAdjustKey = null;
                    render();
                });
                row.append(apply, cancel);

                form.append(lenLabel, shapeSel.label, paceSel.label, orderSel.label, musicSel.label, row);
                form.addEventListener('submit', async (ev) => {
                    ev.preventDefault();
                    const settings = {
                        seconds: Math.max(3, Number(lenInput.value) || 30),
                        shape: shapeSel.select.value,
                        pace: paceSel.select.value,
                        order: orderSel.select.value,
                        music: Number(musicSel.select.value) || 0,
                    };
                    const updated = await engine.call('adjustIdea', idea.key, JSON.stringify(settings));
                    if (updated && updated.ok !== false && updated.key) {
                        const idx = current.findIndex((c) => c.key === idea.key);
                        if (idx >= 0) current.splice(idx, 1, updated);
                        openAdjustKey = null;
                        await persistPrefs();
                        pushHistory(current);
                        render();
                    } else {
                        onStatus?.(updated?.error || 'Could not adjust idea');
                    }
                });
                card.appendChild(form);
            }

            container.appendChild(card);
        }
    };

    const stepHistory = (delta) => {
        const nextIdx = historyIndex + delta;
        if (nextIdx < 0 || nextIdx >= snapshots.length) return;
        historyIndex = nextIdx;
        current = snapshots[historyIndex].map((c) => ({ ...c }));
        openDismissKey = null;
        openAdjustKey = null;
        render();
    };

    container.addEventListener('keydown', (ev) => {
        const tag = ev.target?.tagName;
        if (tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT') return;
        if (ev.key === 'ArrowLeft') {
            stepHistory(-1);
        } else if (ev.key === 'ArrowRight') {
            stepHistory(1);
        }
    });

    return {
        setIdeas(list, { push = false } = {}) {
            current = Array.isArray(list) ? list.map((c) => ({ ...c })) : [];
            openDismissKey = null;
            openAdjustKey = null;
            if (current.length === 0) {
                snapshots = [];
                historyIndex = -1;
            } else if (push) {
                pushHistory(current);
            } else {
                const copy = current.map((c) => ({ ...c }));
                if (snapshots.length === 0) {
                    snapshots = [copy];
                    historyIndex = 0;
                } else {
                    snapshots[historyIndex] = copy;
                }
            }
            render();
        },
        clearPlaying() {
            if (playingKey !== null) {
                playingKey = null;
                render();
            }
        },
        getIdeas: () => current,
        render,
    };
}
