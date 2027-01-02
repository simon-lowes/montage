// Tester feedback form ("Tell us what you found") sending only counts and browser/OS info — never file names, frames, or sound.

const REPORT_ENDPOINT = 'https://reports.montage.simonlowes.cloud/v1/report';

function detectBrowser() {
    const ua = navigator.userAgent || '';
    const m = ua.match(/(Edg|Chrome|Firefox|Safari)\/([\d.]+)/);
    return m ? `${m[1]} ${m[2]}` : 'Unknown browser';
}

function detectOs() {
    const p = navigator.userAgentData?.platform || navigator.platform || '';
    if (/mac/i.test(p)) return 'macOS';
    if (/win/i.test(p)) return 'Windows';
    if (/linux/i.test(p)) return 'Linux';
    return p || 'Unknown OS';
}

function summarizeTiles(tiles) {
    const counts = new Map();
    for (const t of tiles || []) {
        const kind = t.kind || (t.status === 'error' ? 'unreadable' : 'other');
        const codec = (t.codec || 'unknown').split('.')[0].toLowerCase().replace(/[^a-z0-9_-]/g, '');
        const key = `${kind}|${codec || 'unknown'}`;
        counts.set(key, (counts.get(key) || 0) + 1);
    }
    if (counts.size === 0) return '0 files added';
    const parts = [];
    for (const [key, n] of counts.entries()) {
        const [kind, codec] = key.split('|');
        parts.push(`${n} ${kind} (${codec})`);
    }
    return parts.join(', ');
}

export function buildReportDetails(tiles, build = 'beta') {
    const header = `MONTAGE web ${build} / ${detectBrowser()} / ${detectOs()}`;
    return `${header}\n${summarizeTiles(tiles)}`;
}

export function initReportForm(getTiles) {
    const openBtn = document.querySelector('[data-testid="report-open-btn"]');
    const dlg = document.querySelector('[data-testid="report-dialog"]');
    if (!openBtn || !dlg) return;

    const form = dlg.querySelector('form');
    const happened = dlg.querySelector('[data-testid="report-happened"]');
    const expected = dlg.querySelector('[data-testid="report-expected"]');
    const reply = dlg.querySelector('[data-testid="report-reply"]');
    const sendBtn = dlg.querySelector('[data-testid="report-send-btn"]');
    const closeBtn = dlg.querySelector('[data-testid="report-close-btn"]');
    const status = dlg.querySelector('[data-testid="report-status"]');

    openBtn.addEventListener('click', () => {
        if (status) status.textContent = '';
        if (typeof dlg.showModal === 'function') dlg.showModal();
        else dlg.setAttribute('open', '');
    });

    closeBtn?.addEventListener('click', () => {
        if (typeof dlg.close === 'function') dlg.close();
        else dlg.removeAttribute('open');
    });

    form?.addEventListener('submit', async (ev) => {
        ev.preventDefault();
        const what = (happened?.value || '').trim();
        const exp = (expected?.value || '').trim();
        if (!what) {
            if (status) status.textContent = 'Please tell us what happened.';
            return;
        }
        const description = exp ? `${what}\n\nExpected: ${exp}` : what;
        const payload = {
            kind: 'bug',
            source: 'web',
            description,
            details: buildReportDetails(getTiles?.() || []),
            replyTo: (reply?.value || '').trim(),
        };
        if (sendBtn) sendBtn.disabled = true;
        if (status) status.textContent = 'Sending…';
        try {
            const resp = await fetch(REPORT_ENDPOINT, {
                method: 'POST',
                headers: { 'content-type': 'application/json' },
                body: JSON.stringify(payload),
            });
            if (!resp.ok) throw new Error(`Could not send (${resp.status}).`);
            if (status) status.textContent = 'Sent — thank you for testing Montage.';
            if (happened) happened.value = '';
            if (expected) expected.value = '';
        } catch (err) {
            if (status) status.textContent = err?.message || 'Could not send report.';
        } finally {
            if (sendBtn) sendBtn.disabled = false;
        }
    });
}
