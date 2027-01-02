// Web Worker hosting Montage's WebAssembly engine (single-threaded, off the UI thread).
'use strict';

importScripts('./engine-build/montage_web.js');
try {
    importScripts('./engine-build/asset-names.js');
} catch {
    // Dev builds without asset-names.js fall back to montage_web.wasm.
}

let sessionPromise = null;

function loadModule(wasmFile) {
    return MontageEngine({
        locateFile: (file) => './engine-build/' + (file === 'montage_web.wasm' && wasmFile ? wasmFile : file),
    }).then((mod) => new mod.Session());
}

function ensureSession() {
    if (!sessionPromise) {
        const hashed = self.MONTAGE_WASM_FILE || '';
        sessionPromise = loadModule(hashed)
            .catch((err) => {
                if (hashed && hashed !== 'montage_web.wasm') {
                    return loadModule('montage_web.wasm');
                }
                throw err;
            })
            .catch((err) => {
                sessionPromise = null;
                throw err;
            });
    }
    return sessionPromise;
}

self.onmessage = async (ev) => {
    const { id, method, args = [] } = ev.data || {};
    try {
        const session = await ensureSession();
        if (method === 'ping') {
            self.postMessage({ id, result: { ok: true } });
            return;
        }
        if (typeof session[method] !== 'function') {
            throw new Error(`Unknown engine method: ${method}`);
        }
        let raw = session[method](...args);
        if (typeof raw === 'string' && (raw.startsWith('{') || raw.startsWith('[') || raw === 'null')) {
            raw = JSON.parse(raw);
        }
        if (ArrayBuffer.isView(raw)) {
            const copy = raw.slice();
            self.postMessage({ id, result: copy }, [copy.buffer]);
        } else {
            self.postMessage({ id, result: raw });
        }
    } catch (err) {
        self.postMessage({ id, error: err && err.message ? err.message : String(err) });
    }
};
