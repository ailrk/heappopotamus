// node cache.js [REST]: a cache that throws out its oldest, for heappopotamus's map by type: 500 Session and 1,000 Entry are in use
// however long it runs, a Leaked for every other one stays, and it never rests: it reckons for a millisecond after each round (or waits REST ms)
class Session { constructor(id) { this.id = id; this.cart = [new Entry(id, 1), new Entry(id, 2)]; this.at = Date.now(); } }
class Entry { constructor(id, k) { this.sku = `sku-${id}-${k}`; this.k = k; } }
class Leaked { constructor(i) { this.note = 'leak ' + i; } }
const cache = new Map(), leaked = [], rest = +(process.argv[2] || 0);
let n = 0;
function round() {
  for (let i = 0; i < 8; i++, n++) {
    cache.set('/s/' + n, new Session(n));
    if (cache.size > 500) cache.delete(cache.keys().next().value);
    if (n % 2 === 0) leaked.push(new Leaked(n));
    JSON.parse(JSON.stringify({ n, page: 'x'.repeat(200) }));
  }
  if (rest) return void setTimeout(round, rest);
  for (const end = performance.now() + 1; performance.now() < end; );
  setImmediate(round);
}
round();
