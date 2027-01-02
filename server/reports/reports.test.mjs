import assert from 'node:assert/strict';
import test from 'node:test';

import { LIMITS, readReport, reportEmail, reportHandler, reportLimiter } from './reports.mjs';
import { addressOf, relayServer } from './relay.mjs';

const VALID_DETAILS = 'MONTAGE web beta / Chrome 131 / Linux\n1 video (avc1), 1 still (image), 1 audio (mp3)';

test('rejects a report without MONTAGE details', () => {
    assert.equal(readReport({ kind: 'bug', source: 'web', description: 'broken', details: 'TOYS web 1' }), null);
    assert.equal(readReport({ kind: 'bug', source: 'web', description: 'broken', details: '' }), null);
    assert.equal(readReport({ kind: 'bug', source: 'web', description: '', details: VALID_DETAILS }), null);
});

test('builds the Montage subject', () => {
    const r = readReport({
        kind: 'bug',
        source: 'web',
        description: 'Export stopped halfway\nSecond line ignored',
        details: VALID_DETAILS,
        replyTo: 'tester@example.com',
    });
    assert.ok(r);
    assert.equal(r.source, 'web');
    const mail = reportEmail(r, { received: new Date('2027-01-01T08:00:00Z') });
    assert.equal(mail.subject, 'Montage web preview: Export stopped halfway');
    assert.match(mail.text, /MONTAGE web beta/);
    assert.match(mail.text, /tester@example\.com/);
});

test('drops unsafe reply-to addresses', () => {
    const r = readReport({
        kind: 'bug',
        source: 'web',
        description: 'Issue',
        details: VALID_DETAILS,
        replyTo: 'Bad <a@b.com>, c@d.com',
    });
    assert.ok(r);
    assert.equal(r.replyTo, '');
});

test('rate limits per address and daily budget', () => {
    let t = 1000;
    const allow = reportLimiter({ perAddress: 2, perDayWeb: 3, now: () => t });
    assert.equal(allow('1.2.3.4', 'web'), true);
    assert.equal(allow('1.2.3.4', 'web'), true);
    assert.equal(allow('1.2.3.4', 'web'), false);
    assert.equal(allow.reason, 'address');
    assert.equal(allow('5.6.7.8', 'web'), true);
    assert.equal(allow('9.10.11.12', 'web'), false);
    assert.equal(allow.reason, 'day');
    t += 24 * 60 * 60 * 1000 + 1;
    assert.equal(allow('1.2.3.4', 'web'), true);
});

test('reportHandler accepts valid report and rejects oversized payload', async () => {
    const sent = [];
    const handle = reportHandler({ send: async (m) => sent.push(m), allow: reportLimiter() });
    const req = new Request('http://relay/v1/report', {
        method: 'POST',
        body: JSON.stringify({ kind: 'bug', source: 'web', description: 'Buttons cramped', details: VALID_DETAILS }),
    });
    const res = await handle(req, '203.0.113.1');
    assert.equal(res.status, 200);
    assert.equal(sent.length, 1);

    const big = new Request('http://relay/v1/report', {
        method: 'POST',
        headers: { 'content-length': String(LIMITS.body + 1) },
        body: '{}',
    });
    const bigRes = await handle(big, '203.0.113.2');
    assert.equal(bigRes.status, 413);
});

test('relayServer handles health, CORS preflight, and address extraction', async () => {
    assert.equal(addressOf({ socket: { remoteAddress: '127.0.0.1' }, headers: { 'x-forwarded-for': '203.0.113.7' } }), '203.0.113.7');
    const server = relayServer(reportHandler({ send: null }), { allowedOrigin: 'https://montage.simonlowes.cloud' });
    await new Promise((r) => server.listen(0, '127.0.0.1', r));
    try {
        const port = server.address().port;
        const h = await fetch(`http://127.0.0.1:${port}/health`);
        assert.equal(h.status, 200);
        const opt = await fetch(`http://127.0.0.1:${port}/v1/report`, { method: 'OPTIONS' });
        assert.equal(opt.status, 204);
        assert.equal(opt.headers.get('access-control-allow-origin'), 'https://montage.simonlowes.cloud');
    } finally {
        server.close();
    }
});
