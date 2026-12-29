// for tests/node_types.py: two threads that run JavaScript, each with a heap of its own. Each keeps 4000 that no collection has moved yet
const { Worker, isMainThread } = require("worker_threads");
class InMain { constructor(i) { this.i = i; } }
class InWorker { constructor(i) { this.i = i; } }
globalThis.kept = [];
if (isMainThread) {
    for (let i = 0; i < 4000; i++) kept.push(new InMain(i));
    new Worker(__filename);
} else {
    for (let i = 0; i < 4000; i++) kept.push(new InWorker(i));
}
setInterval(() => {}, 1e9);
