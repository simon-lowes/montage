// Promise-based client wrapping web/worker.js for Montage's WebAssembly engine.
export class Engine {
    constructor(worker) {
        this.worker = worker;
        this.nextId = 1;
        this.pending = new Map();
        worker.addEventListener('message', (ev) => {
            const { id, result, error } = ev.data || {};
            const entry = this.pending.get(id);
            if (!entry) return;
            this.pending.delete(id);
            if (error) entry.reject(new Error(error));
            else entry.resolve(result);
        });
        worker.addEventListener('error', (ev) => {
            const err = new Error(ev.message || 'Engine worker error');
            for (const entry of this.pending.values()) entry.reject(err);
            this.pending.clear();
        });
    }

    static async start(workerUrl = new URL('./worker.js', import.meta.url)) {
        const worker = new Worker(workerUrl);
        const engine = new Engine(worker);
        await engine.call('ping');
        return engine;
    }

    call(method, ...args) {
        const id = this.nextId++;
        const transfer = [];
        for (const a of args) {
            if (ArrayBuffer.isView(a) && a.buffer && !transfer.includes(a.buffer)) {
                transfer.push(a.buffer);
            }
        }
        return new Promise((resolve, reject) => {
            this.pending.set(id, { resolve, reject });
            this.worker.postMessage({ id, method, args }, transfer);
        });
    }
}
