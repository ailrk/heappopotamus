// Where nothing is: gaps in a list, and what was deleted from a map and a set. V8 keeps a mark in each such place
class List extends Array {}
class Table extends Map {}
class Group extends Set {}
const list = List.from([1, 2, "three", 4, 5]), table = new Table(), group = new Group(["x", "y", "z"]);
delete list[1], delete list[3];
for (let i = 0; i < 6; i++) table.set("k" + i, i);
table.delete("k1"), table.delete("k2"), group.delete("y");
global.gaps = [list, table, group];
setInterval(() => {}, 1e6);
