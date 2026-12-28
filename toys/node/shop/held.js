// node --expose-gc held.js: 300 each of what is held in ways that are easily missed, all in use, for heappopotamus's map by type
const { EventEmitter } = require('events');
const N = 300, out = [], keys = [], map = new Map(), set = new Set(), weak = new WeakMap(), symbol = Symbol('s'), emitter = new EventEmitter();
class InWeakMap { constructor(i) { this.i = i; } }
class InTimer { constructor(i) { this.i = i; } }
class InClosure { constructor(i) { this.i = i; } }
class InAsync { constructor(i) { this.i = i; } }
class InGenerator { constructor(i) { this.i = i; } }
class BySymbol { constructor(i) { this.i = i; } }
class AsKey { constructor(i) { this.i = i; } }
class InSet { constructor(i) { this.i = i; } }
class InListener { constructor(i) { this.i = i; } }
class InProxy { constructor(i) { this.i = i; } }
class Bound { constructor(i) { this.i = i; } }
emitter.setMaxListeners(0);
async function wait(o) { await new Promise((go) => out.push(go)); return o.i; }
function* walk(o) { yield 1; return o; }
for (let i = 0; i < N; i++) {
  keys.push({}); weak.set(keys[i], new InWeakMap(i));
  setTimeout(() => {}, 1e8, new InTimer(i));
  const c = new InClosure(i), l = new InListener(i), g = walk(new InGenerator(i));
  g.next(); out.push(() => c, g, { [symbol]: new BySymbol(i) }, new Proxy(new InProxy(i), {}), function () { return this; }.bind(new Bound(i)));
  wait(new InAsync(i)); map.set(new AsKey(i), i); set.add(new InSet(i)); emitter.on('x', () => l);
}
gc(); gc();
globalThis.all = [keys, out, map, set, weak, emitter];
setInterval(() => {}, 1e9);
