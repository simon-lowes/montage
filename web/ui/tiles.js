// Renders Simple mode's media tiles with dropzone, duration badges, waveform cards, progress, and sample kit CTA.
import { iconEl } from './icons.js';

function fmtDuration(sec) {
    const s = Math.max(0, Math.round(Number(sec) || 0));
    const m = Math.floor(s / 60);
    const r = s % 60;
    return `${m}:${String(r).padStart(2, '0')}`;
}

export function renderTiles(container, tiles, { onAddToStory, onAddSampleMusic, onLoadSampleKit, onOpenPicker }) {
    container.innerHTML = '';

    if (tiles.length === 0) {
        const drop = document.createElement('div');
        drop.className = 'media-dropzone';
        drop.appendChild(iconEl('upload'));

        const title = document.createElement('p');
        title.className = 'dropzone-title';
        title.textContent = 'Drop photos, videos and music';
        const sub = document.createElement('p');
        sub.className = 'dropzone-sub';
        sub.textContent = 'Processed locally in your browser. Nothing is uploaded.';

        const actions = document.createElement('div');
        actions.className = 'dropzone-actions';

        if (onOpenPicker) {
            const choose = document.createElement('button');
            choose.type = 'button';
            choose.className = 'primary';
            choose.append(iconEl('plus'), document.createTextNode('Choose files'));
            choose.addEventListener('click', () => onOpenPicker());
            actions.appendChild(choose);
        }

        const sampleKit = document.createElement('button');
        sampleKit.type = 'button';
        sampleKit.className = 'sample-kit-btn';
        sampleKit.dataset.testid = 'load-sample-kit-btn';
        sampleKit.append(iconEl('sample'), document.createTextNode('Try sample clips'));
        sampleKit.addEventListener('click', () => onLoadSampleKit?.());
        actions.appendChild(sampleKit);

        drop.append(title, sub, actions);
        container.appendChild(drop);
        return;
    }

    const grid = document.createElement('div');
    grid.className = 'tile-grid';
    for (const t of tiles) {
        const card = document.createElement('article');
        card.className = 'media-tile' + (t.status === 'error' ? ' is-error' : '') + (t.kind === 'audio' ? ' is-audio' : '');
        card.dataset.testid = 'media-tile';
        card.dataset.name = t.name;
        card.dataset.status = t.status;
        card.setAttribute('aria-label', t.name);

        const mediaBox = document.createElement('div');
        mediaBox.className = 'tile-media';

        if (t.thumbUrl) {
            const img = document.createElement('img');
            img.src = t.thumbUrl;
            img.alt = '';
            mediaBox.appendChild(img);
        } else if (t.kind === 'audio') {
            const wave = document.createElement('div');
            wave.className = 'tile-audio-art';
            wave.setAttribute('aria-hidden', 'true');
            const bars = document.createElement('span');
            bars.className = 'tile-waveform';
            for (let i = 0; i < 11; i++) bars.appendChild(document.createElement('i'));
            wave.append(iconEl('music'), bars);
            mediaBox.appendChild(wave);
        } else {
            const ph = document.createElement('div');
            ph.className = 'tile-placeholder';
            ph.textContent = t.status === 'error' ? '!' : '…';
            mediaBox.appendChild(ph);
        }

        if (t.duration > 0) {
            const dur = document.createElement('span');
            dur.className = 'tile-duration';
            dur.textContent = fmtDuration(t.duration);
            mediaBox.appendChild(dur);
        }

        if (t.status === 'reading' || t.status === 'analysing') {
            const bar = document.createElement('div');
            bar.className = 'tile-progress';
            const fill = document.createElement('span');
            fill.style.width = `${Math.round((t.progress || 0) * 100)}%`;
            bar.appendChild(fill);
            mediaBox.appendChild(bar);
        }

        if (t.status === 'ready' && t.id && onAddToStory) {
            const btn = document.createElement('button');
            btn.type = 'button';
            btn.className = 'tile-add';
            btn.dataset.testid = 'tile-add';
            btn.append(iconEl('plus'), document.createTextNode(t.kind === 'audio' ? 'Use music' : 'Add'));
            btn.setAttribute('aria-label', `Add ${t.name} to story`);
            btn.addEventListener('click', (ev) => {
                ev.stopPropagation();
                onAddToStory(t);
            });
            mediaBox.appendChild(btn);
            card.addEventListener('dblclick', () => onAddToStory(t));
        }

        card.appendChild(mediaBox);

        const title = document.createElement('div');
        title.className = 'tile-name';
        title.title = t.name;
        title.textContent = t.name;
        card.appendChild(title);

        if (t.error) {
            const err = document.createElement('div');
            err.className = 'tile-error';
            err.dataset.testid = 'tile-error';
            err.textContent = t.error;
            card.appendChild(err);
        }

        grid.appendChild(card);
    }
    container.appendChild(grid);

    const footer = document.createElement('div');
    footer.className = 'tiles-footer';
    const sampleBtn = document.createElement('button');
    sampleBtn.type = 'button';
    sampleBtn.className = 'link-btn sample-music-btn';
    sampleBtn.dataset.testid = 'sample-music-btn';
    sampleBtn.textContent = 'Add sample music (CC0)';
    sampleBtn.addEventListener('click', () => onAddSampleMusic?.());
    footer.appendChild(sampleBtn);
    container.appendChild(footer);
}
