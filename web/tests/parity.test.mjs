import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const DUMP_JS = path.join(ROOT, 'web/engine-build/ideas_dump.js');
const EXPECTED_PATH = path.join(ROOT, 'tests/data/ideas/expected-ideas.json');

test('web ideas match native desktop ideas', () => {
    const expected = JSON.parse(fs.readFileSync(EXPECTED_PATH, 'utf8'));
    const out = execFileSync(process.execPath, [DUMP_JS, '/data/ideas'], { encoding: 'utf8' });
    const actual = JSON.parse(out);
    assert.deepStrictEqual(actual, expected);
});
