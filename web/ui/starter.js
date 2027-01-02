// Starter pack popover menu: loads starter.json (CC0 music, sound effects, and 8 title styles).
import { iconEl } from './icons.js';

function positionFallback(trigger, popover) {
    if (CSS.supports?.('position-area: block-end')) return;
    const rect = trigger.getBoundingClientRect();
    const popRect = popover.getBoundingClientRect();
    const w = popRect.width || 270;
    const h = popRect.height || 320;
    const maxLeft = Math.max(8, window.innerWidth - w - 8);
    const maxTop = Math.max(8, window.innerHeight - h - 8);
    const top = Math.min(maxTop, rect.bottom + 6);
    const left = Math.max(8, Math.min(maxLeft, rect.left));
    popover.style.position = 'fixed';
    popover.style.left = `${Math.round(left)}px`;
    popover.style.top = `${Math.round(top)}px`;
    popover.style.margin = '0';
}

export function initStarterPack({ button, popover, starterBase, onPickMedia, onPickTitle, onStatus }) {
    if (!button || !popover) return { loaded: false };

    let packPromise = null;
    let enterOnOpen = false;
    let pointerTrigger = false;

    const loadPack = () => {
        if (!packPromise) {
            packPromise = fetch(new URL('starter.json', starterBase))
                .then((r) => {
                    if (!r.ok) throw new Error('Starter pack unavailable');
                    return r.json();
                })
                .then((pack) => {
                    renderMenu(pack);
                    return pack;
                })
                .catch((err) => {
                    popover.textContent = err.message || 'Could not load starter pack.';
                    onStatus?.(err.message || 'Could not load starter pack');
                    return null;
                });
        }
        return packPromise;
    };

    const items = () => Array.from(popover.querySelectorAll('button.starter-item:not(:disabled)'));

    const closeMenu = (restoreFocus = false) => {
        try {
            if (popover.matches?.(':popover-open')) popover.hidePopover();
            else popover.hidden = true;
        } catch {
            popover.hidden = true;
        }
        if (restoreFocus) button.focus({ preventScroll: true });
    };

    const makeSection = (heading, entries) => {
        const sec = document.createElement('div');
        sec.className = 'starter-section';
        sec.setAttribute('role', 'group');
        sec.setAttribute('aria-label', heading);
        const label = document.createElement('div');
        label.className = 'starter-section-label';
        label.textContent = heading;
        sec.appendChild(label);
        for (const entry of entries) sec.appendChild(entry);
        return sec;
    };

    const renderMenu = (pack) => {
        popover.innerHTML = '';
        const music = (pack.media || []).filter((m) => m.kind === 'music').map((m) => {
            const b = document.createElement('button');
            b.type = 'button';
            b.className = 'starter-item';
            b.dataset.testid = `starter-media-${m.name.toLowerCase().replace(/[^a-z0-9]+/g, '-')}`;
            b.setAttribute('role', 'menuitem');
            const name = document.createElement('span');
            name.textContent = m.name;
            const hint = document.createElement('span');
            hint.className = 'starter-hint';
            hint.textContent = 'CC0';
            b.append(iconEl('music'), name, hint);
            b.addEventListener('click', () => {
                closeMenu(true);
                onPickMedia?.(m);
            });
            return b;
        });

        const sounds = (pack.media || []).filter((m) => m.kind === 'sound').map((m) => {
            const b = document.createElement('button');
            b.type = 'button';
            b.className = 'starter-item';
            b.dataset.testid = `starter-media-${m.name.toLowerCase().replace(/[^a-z0-9]+/g, '-')}`;
            b.setAttribute('role', 'menuitem');
            const name = document.createElement('span');
            name.textContent = m.name;
            const hint = document.createElement('span');
            hint.className = 'starter-hint';
            hint.textContent = 'CC0';
            b.append(iconEl('sound'), name, hint);
            b.addEventListener('click', () => {
                closeMenu(true);
                onPickMedia?.(m);
            });
            return b;
        });

        const titles = (pack.titles || []).map((t) => {
            const b = document.createElement('button');
            b.type = 'button';
            b.className = 'starter-item';
            b.dataset.testid = `starter-title-${t.id}`;
            b.dataset.titleId = t.id;
            b.setAttribute('role', 'menuitem');
            const name = document.createElement('span');
            name.textContent = t.name;
            b.append(iconEl('title'), name);
            b.addEventListener('click', () => {
                closeMenu(true);
                onPickTitle?.(t);
            });
            return b;
        });

        const group = document.createElement('div');
        group.className = 'starter-menu-list';
        group.setAttribute('role', 'menu');
        group.setAttribute('aria-labelledby', button.id);

        if (titles.length) group.appendChild(makeSection('Title styles', titles));
        if (music.length) group.appendChild(makeSection('Music (CC0)', music));
        if (sounds.length) group.appendChild(makeSection('Sound effects (CC0)', sounds));
        popover.appendChild(group);
    };

    button.addEventListener('pointerdown', () => {
        pointerTrigger = true;
    });

    button.addEventListener('click', async () => {
        await loadPack();
        enterOnOpen = !pointerTrigger;
        pointerTrigger = false;
        // Fallback if popover API is absent
        if (!('popover' in HTMLElement.prototype)) {
            const open = popover.hidden;
            popover.hidden = !open;
            button.setAttribute('aria-expanded', String(open));
            if (open) {
                positionFallback(button, popover);
                if (enterOnOpen) items()[0]?.focus({ preventScroll: true });
            }
        }
    });

    button.addEventListener('keydown', (ev) => {
        if (ev.key === 'ArrowDown') {
            ev.preventDefault();
            enterOnOpen = true;
            pointerTrigger = false;
            button.click();
            requestAnimationFrame(() => {
                if (popover.matches?.(':popover-open')) items()[0]?.focus({ preventScroll: true });
            });
        }
    });

    popover.addEventListener('beforetoggle', (ev) => {
        if (ev.newState === 'open') {
            loadPack();
            positionFallback(button, popover);
        }
    });

    popover.addEventListener('toggle', (ev) => {
        const isOpen = ev.newState === 'open';
        button.setAttribute('aria-expanded', String(isOpen));
        if (isOpen) {
            positionFallback(button, popover);
            if (enterOnOpen) {
                enterOnOpen = false;
                requestAnimationFrame(() => items()[0]?.focus({ preventScroll: true }));
            }
        }
    });

    popover.addEventListener('keydown', (ev) => {
        const list = items();
        if (!list.length) return;
        const idx = list.indexOf(document.activeElement);
        if (ev.key === 'Escape') {
            ev.preventDefault();
            ev.stopPropagation();
            closeMenu(true);
        } else if (ev.key === 'ArrowDown') {
            ev.preventDefault();
            list[(idx + 1) % list.length].focus({ preventScroll: true });
        } else if (ev.key === 'ArrowUp') {
            ev.preventDefault();
            list[(idx - 1 + list.length) % list.length].focus({ preventScroll: true });
        } else if (ev.key === 'Home') {
            ev.preventDefault();
            list[0].focus({ preventScroll: true });
        } else if (ev.key === 'End') {
            ev.preventDefault();
            list[list.length - 1].focus({ preventScroll: true });
        } else if (ev.key === 'Tab') {
            closeMenu(false);
        }
    });

    return { loadPack };
}
