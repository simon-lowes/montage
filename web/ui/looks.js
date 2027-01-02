// Canvas filter approximations matching SimpleStory::looks() for live preview and export.
export const LOOK_FILTERS = {
    '': 'none',
    warm: 'sepia(0.22) saturate(1.18) brightness(1.03)',
    cool: 'hue-rotate(12deg) saturate(0.95) brightness(1.02)',
    vivid: 'contrast(1.12) saturate(1.38)',
    faded: 'contrast(0.84) saturate(0.76) brightness(1.08)',
    black_white: 'grayscale(1) contrast(1.06)',
};

export function filterForLook(lookId) {
    return LOOK_FILTERS[lookId || ''] || 'none';
}

export function withLookFilter(ctx, lookId, drawFn) {
    const f = filterForLook(lookId);
    if (f === 'none' || !('filter' in ctx)) {
        drawFn();
        return;
    }
    ctx.save();
    ctx.filter = f;
    try {
        drawFn();
    } finally {
        ctx.restore();
    }
}
