// A made-up shop for heappopotamus's map by type: how many there are of each is known. `node shop.js [gc]`: with `gc` (and
// --expose-gc) after two collections. Customers and orders are classes in a file each; a line of an order is a plain object, two
// shapes of it; a package's own objects; all kinds of text; a map, a set, a class made of another.
const { Customer, Order, Gold } = require("./lib/people");
const { Till } = require("tills");

const customers = [], orders = [], tills = [], sizes = new Map(), seen = new Set();
for (let i = 0; i < 300; i++) customers.push(i % 10 ? new Customer("customer-" + i, 20 + (i % 60)) : new Gold("customer-" + i, 20 + (i % 60), i / 7));
for (let i = 0; i < 1200; i++) {
  const o = new Order(customers[i % 300], i);
  for (let k = 0; k < 3; k++) o.lines.push(k == 2 ? { what: "gift", n: k, note: null } : { what: "item " + k, n: k });
  orders.push(o);
  customers[i % 300].best = o;
}
for (let i = 0; i < 50; i++) tills.push(new Till(i));
for (let i = 0; i < 80; i++) sizes.set("size " + i, i), seen.add(customers[i]);
const late = customers.slice(0, 40);
late.forEach((c, i) => { c.since = i; });          // fields that came later: another map of V8's, the same class
const table = {};                                   // an object used as a table: V8 keeps it as a dictionary
for (let i = 0; i < 2000; i++) table["key" + i] = i;
delete table.key7;
const said = {
  plain: "an ordinary text", wide: "日本語 ä 🦛", joined: ("left " + customers[0].name).padEnd(30, ".") + customers[1].name, part: "x".repeat(40).slice(3, 33),
  whole: 42, below: -7, real: 0.1, big: 12345678901234567890n, yes: true, no: false, none: null, not: undefined, nan: NaN, far: 2 ** 40,
  day: new Date(Date.UTC(2024, 1, 29, 12, 30)), like: /a+b/gi, sym: Symbol("mark"), list: [1, 2, 3], real_list: [0.5, 1.5], holes: [1, , 3],
  fn: function named() {}, arrow: () => 1, bytes: Buffer.from("some bytes"), typed: new Float64Array([1, 2.5]), err: new Error("went wrong"),
};
class Held { constructor(n) { this.n = n; } }
const counters = Array.from({ length: 70 }, (_, i) => { const held = new Held(i); return () => held.n++; });   // closures
if (process.argv.includes("gc")) global.gc(), global.gc();
global.shop = { customers, orders, tills, sizes, seen, late, table, said, counters };
console.log("open");
if (process.env.SHOP_READY) {                       // a file to be made once nothing more is moved: all that stays is old by then
  const { setFlagsFromString } = require("v8");
  setFlagsFromString("--no-compact");               // (V8 collects twice more after 8 s at rest, and moved all names then, now and then)
  setFlagsFromString("--expose-gc");
  const collect = require("vm").runInNewContext("gc");
  collect(), collect();
  require("fs").writeFileSync(process.env.SHOP_READY, "");
}
if (process.argv.includes("snapshot")) require("v8").writeHeapSnapshot(process.argv[process.argv.indexOf("snapshot") + 1]);
if (process.argv.includes("busy")) {
  const leak = [];
  class Session { constructor(i) { this.agent = "agent " + i; this.since = i; } }
  let last, n = 0;
  setInterval(() => { for (let i = 0; i < 4000; i++) last = new Order(customers[i % 300], i); for (let i = 0; i < 20; i++) leak.push(new Session(n++)); }, 10);
}
setInterval(() => {}, 1e6);
