// for tests/node_types.py: 40,000 plain objects, no two with the same fields; and later a class
globalThis.kept = [];
for (let i = 0; i < 200; i++)
    for (let k = 0; k < 200; k++) {
        const one = {};
        one["a" + i] = 1;
        one["b" + k] = 2;
        kept.push(one);
    }
setTimeout(() => {
    class Late { constructor(i) { this.i = i; } }
    for (let i = 0; i < 5000; i++) kept.push(new Late(i));
}, 4000);
setInterval(() => {}, 1e9);
