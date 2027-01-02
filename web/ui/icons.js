// Crisp 16x16 inline SVG icon factory (strict-CSP safe, inherits currentColor).
const ICON_PATHS = {
    play: '<path fill="currentColor" d="M4.5 2.75a.75.75 0 0 1 1.15-.63l8 5.25a.75.75 0 0 1 0 1.26l-8 5.25A.75.75 0 0 1 4.5 13.25z"/>',
    pause: '<path fill="currentColor" d="M3.5 2.5h3.25v11H3.5zm5.75 0h3.25v11H9.25z"/>',
    fullscreen: '<path fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" d="M2.5 6V2.5H6m4 0h3.5V6m0 4v3.5H10m-4 0H2.5V10"/>',
    split: '<path fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" d="M8 2v12M5 5.5 2.5 8 5 10.5M11 5.5 13.5 8 11 10.5"/>',
    undo: '<path fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" d="M6 3.5 2.5 7 6 10.5M3 7h6.5a4 4 0 0 1 0 8H8"/>',
    redo: '<path fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" d="M10 3.5 13.5 7 10 10.5M13 7H6.5a4 4 0 0 0 0 8H8"/>',
    plus: '<path fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" d="M8 3v10M3 8h10"/>',
    upload: '<path fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" d="M8 10.5V3m0 0L4.8 6.2M8 3l3.2 3.2M2.5 11v1.5A1 1 0 0 0 3.5 13.5h9a1 1 0 0 0 1-1V11"/>',
    sample: '<path fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round" d="M2.5 3.5h11v9h-11zm0 3h11M6 3.5v3m4-3v3"/><path fill="currentColor" d="M6.8 8.4l3.2 1.6-3.2 1.6z"/>',
    starter: '<path fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round" d="M2.5 6.5h11v7h-11zM2.5 6.5l1.5-3h8l1.5 3M8 6.5v7"/>',
    chevronDown: '<path fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round" d="m4 6.2 4 3.8 4-3.8"/>',
    export: '<path fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" d="M8 2.5v7.5m0 0L5 7m3 3 3-3M2.5 11.5v1a1 1 0 0 0 1 1h9a1 1 0 0 0 1-1v-1"/>',
    project: '<path fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round" d="M3 2.5h6.5L13 6v7.5H3zM9.5 2.5V6H13M5.5 9.5h5M5.5 11.5h3.5"/>',
    title: '<path fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round" d="M3 4V3h10v1M8 3v10M5.5 13h5"/>',
    music: '<path fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" d="M6.5 12V4l6.5-1.5V10.5"/><circle cx="4.75" cy="12" r="1.75" fill="none" stroke="currentColor" stroke-width="1.4"/><circle cx="11.25" cy="10.5" r="1.75" fill="none" stroke="currentColor" stroke-width="1.4"/>',
    sound: '<path fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round" d="M3 6.5h2.4L8.5 4v8L5.4 9.5H3zm8-1.3a3.6 3.6 0 0 1 0 5.6"/>',
    trash: '<path fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round" d="M3 4.5h10M6 4.5V3h4v1.5M4.5 4.5l.6 8.5h5.8l.6-8.5"/>',
    prev: '<path fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round" d="M10 3.5 5.5 8 10 12.5"/>',
    next: '<path fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round" d="M6 3.5 10.5 8 6 12.5"/>',
};

export function iconSvg(name) {
    const inner = ICON_PATHS[name] || '';
    return `<svg class="ui-icon" viewBox="0 0 16 16" width="14" height="14" aria-hidden="true" focusable="false">${inner}</svg>`;
}

export function iconEl(name) {
    const tpl = document.createElement('template');
    tpl.innerHTML = iconSvg(name);
    return tpl.content.firstElementChild;
}
