// node --expose-gc kept.js HOW ROUNDS EACH: so many Box as ROUNDS x EACH are kept and as many Gone thrown away, with a young
// collection (minor) or a whole one (major) after each round; then it is quiet, for heappopotamus's count by type
class Box { constructor(i) { this.i = i; this.next = null; } }
class Gone { constructor(i) { this.i = i; } }
const [how, rounds, each] = process.argv.slice(2), kept = [];
for (let r = 0; r < +rounds; r++) {
  for (let i = 0; i < +each; i++) { kept.push(new Box(i)); new Gone(i); }
  if (how !== 'none') gc(how === 'minor' ? { type: 'minor' } : undefined);
}
globalThis.kept = kept;
setInterval(() => {}, 1e9);
