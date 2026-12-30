// chosen_moves.js: 12,000 leaves, eleven of twelve of which go within ten seconds, while the collector runs several times a second (tests/chosen_moves.py)
class Leaf {
    constructor(i) {
        this.id = 100000 + i;
        this.twice = 2 * i;
    }
}
const keep = [];
for (let i = 0; i < 12000; i++) keep.push(new Leaf(i));
let from = 0;
setInterval(() => {
    const junk = [];
    for (let i = 0; i < 60000; i++) junk.push({ a: i, b: [i] });
    for (let k = 0; k < 150 && from < 11990; k++, from++) if (from % 12) keep[from] = null;
}, 120);
