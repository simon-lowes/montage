// Renders Simple mode's media tiles with progress bars, errors, and starter-pack trigger.
export function renderTiles(container, tiles, { onAddToStory, onAddSampleMusic }) {
    container.innerHTML = '';

    if (tiles.length === 0) {
        const p = document.createElement('p');
        p.className = 'empty-hint';
        p.textContent = 'Drop photos, videos and music here. Nothing is uploaded.';
        container.appendChild(p);
    } else {
        const grid = document.createElement('div');
        grid.className = 'tile-grid';
        for (const t of tiles) {
            const card = document.createElement('article');
            card.className = 'media-tile' + (t.status === 'error' ? ' is-error' : '');
            card.dataset.testid = 'media-tile';
            card.dataset.name = t.name;
            card.dataset.status = t.status;
            card.setAttribute('aria-label', t.name);

            if (t.thumbUrl) {
                const img = document.createElement('img');
                img.src = t.thumbUrl;
                img.alt = '';
                card.appendChild(img);
            } else {
                const ph = document.createElement('div');
                ph.className = 'tile-placeholder';
                ph.textContent = t.kind === 'audio' ? '♪' : (t.status === 'error' ? '!' : '…');
                card.appendChild(ph);
            }

            const title = document.createElement('div');
            title.className = 'tile-name';
            title.textContent = t.name;
            card.appendChild(title);

            if (t.status === 'reading' || t.status === 'analysing') {
                const bar = document.createElement('div');
                bar.className = 'tile-progress';
                const fill = document.createElement('span');
                fill.style.width = `${Math.round((t.progress || 0) * 100)}%`;
                bar.appendChild(fill);
                card.appendChild(bar);
            }

            if (t.error) {
                const err = document.createElement('div');
                err.className = 'tile-error';
                err.dataset.testid = 'tile-error';
                err.textContent = t.error;
                card.appendChild(err);
            } else if (t.status === 'ready' && t.id && onAddToStory) {
                const btn = document.createElement('button');
                btn.type = 'button';
                btn.className = 'tile-add';
                btn.dataset.testid = 'tile-add';
                btn.textContent = t.kind === 'audio' ? 'Use music' : 'Add';
                btn.setAttribute('aria-label', `Add ${t.name} to story`);
                btn.addEventListener('click', () => onAddToStory(t));
                card.appendChild(btn);
            }

            grid.appendChild(card);
        }
        container.appendChild(grid);
    }

    const sampleBtn = document.createElement('button');
    sampleBtn.type = 'button';
    sampleBtn.className = 'link-btn sample-music-btn';
    sampleBtn.dataset.testid = 'sample-music-btn';
    sampleBtn.textContent = 'Use sample music';
    sampleBtn.addEventListener('click', () => onAddSampleMusic?.());
    container.appendChild(sampleBtn);
}
