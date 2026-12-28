// A Node program with a heap worth looking at: objects of a class of its own (their fields in the
// object), plain objects, strings (one-byte, two-byte, cons), arrays of numbers and of objects,
// maps, numbers past a small integer, all kept alive. `node toys/node/toy.js`.
class Person {
  constructor(name, age) {
    this.name = name;
    this.age = age;
    this.friends = [];
  }
}
const people = [];
for (let i = 0; i < 300; i++) people.push(new Person("person-" + i, 20 + (i % 50)));
people.forEach((p, i) => p.friends.push(people[(i * 7) % 300]));
const index = new Map(people.map((p) => [p.name, p]));
let root = null;
function insert(t, k) {
  if (!t) return { key: k, left: null, right: null };
  if (k < t.key) t.left = insert(t.left, k); else t.right = insert(t.right, k);
  return t;
}
for (let i = 0; i < 200; i++) root = insert(root, (i * 7919) % 1000);
const floats = Array.from({ length: 100 }, (_, i) => i / 7);
const words = Array.from({ length: 100 }, (_, i) => "w".repeat((i % 5) + 1) + "-" + i);
const unicode = ["héllo wörld", "naïve café", "日本語"];
const line = "これは長い一行のテキストです。そのうちの一部だけを、もう一つの文字列が使っています"; // (and slices of it, and of two put together)
const slices = [line.slice(15, 34), ("<" + "-".repeat(20) + ">" + line).slice(30, 60)];
const config = { host: "localhost", port: 8080, debug: true, ratio: 0.75 };
setInterval(() => [people, index, root, floats, words, unicode, slices, config], 1000);
