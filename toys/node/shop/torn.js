// for tests/node_torn.py: a text of two, a part of a text, and a list, each of which it spoils in memory. Their letters stand nowhere
// but in themselves: this file has them the other way round
const text = (back) => Buffer.from([...back].reverse().join("")).toString("latin1");
class Holder {
    constructor() {
        const whole = text("z".repeat(40) + "elohw-eht-eldeen");
        this.joined = text("x".repeat(40) + "tfel-eldeen") + text("y".repeat(40) + "thgir-eldeen");
        this.part = whole.slice(3, 40);
    }
}
class List extends Array {}
globalThis.held = new Holder();
globalThis.list = List.from([text("v".repeat(40) + "tsrif-eldeen"), text("w".repeat(40) + "dnoces-eldeen")]);
for (let i = 0; i < 3; i++) gc(); // (old by then, and moved no more)
setInterval(() => {}, 1e9);
