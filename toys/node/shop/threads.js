// Threads of the program's own, each with a heap of its own beside the first one's: they begin when a line comes (and at once with
// `now`), and each fills it. Run with --expose-gc
const { Worker, isMainThread } = require("node:worker_threads");
const many = (n, f) => Array.from({ length: n }, (_, i) => f(i));

class Tray extends Map { constructor(i) { super([[i, i]]); this.i = i; } }
class Task { constructor(i) { this.i = i; } }
class Fresh { constructor(i) { this.i = i; } }
class 名前 { constructor(i) { this.i = i; } }

if (isMainThread) {
    globalThis.keep = { trays: many(500, i => new Tray(i)), names: many(70, i => new 名前(i)) };
    gc(), gc();
    const begin = () => many(3, () => new Worker(__filename));
    if (process.argv[2] == "now") begin();
    setTimeout(begin, process.argv[2] == "now" ? 1e9 : Number(process.argv[2]));
} else {
    const keep = globalThis.keep = { tasks: many(400, i => new Task(i)), trays: many(200, i => new Tray(i)), fresh: new Array(300).fill(null) };
    gc(), gc();
    for (let i = 0; i < 300; i++) keep.fresh[i] = new Fresh(i); // (these are young, and stay so)
    setInterval(() => {}, 1e6);
}
