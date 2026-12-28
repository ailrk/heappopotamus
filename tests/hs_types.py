#!/usr/bin/env python3
"""hs_types.py HEAPPOPOTAMUS TOY [MAPPED]: a Haskell heap by type, where the numbers are known (toys/hs/Types.hs; MAPPED: the
same built with -finfo-table-map, which says where a thunk is made). Prints what is wrong; exits 1 if anything is."""
import os, re, subprocess, sys

hp = sys.argv[1]
wrong = []


def heap(program, *options):
    rts = ["+RTS", *options, "-RTS"] if options else []
    out = subprocess.run([hp, "index", "--after", "1500", "--types", program, *rts], capture_output=True, text=True, errors="replace").stdout
    types, holds, rooms = {}, {}, {}
    for f in (line.split("\t") for line in out.split("\n")):
        if f[0] == "type" and len(f) == 11:
            types[f"{f[7]}.{f[8]}".lstrip(".")] = dict(whose=f[1], kind=f[2], count=int(f[3]), bytes=int(f[4]), young=int(f[5]), made=f[9], key=f[10])
        elif f[0] == "holds" and len(f) == 4:
            holds[f[2], f[3]] = int(f[1])
        elif f[0] == "room" and len(f) == 3:
            rooms[f[2]] = int(f[1])
    return types, holds, rooms


def expect(what, true, shown=""):
    if not true:
        wrong.append(f"{what}: {shown!r}")


# with each of GHC's collectors: many threads, one that doesn't move, one generation
ways = [(program, ()) for program in sys.argv[2:]] + [(sys.argv[-1], o) for o in (("-N4",), ("--nonmoving-gc",), ("--nonmoving-gc", "-N4"), ("-G1",), ("-c",))]
for toy, options in ways:
    mapped = toy == sys.argv[-1] and len(sys.argv) > 3
    types, holds, rooms = heap(toy, *options)
    program = " ".join([os.path.basename(toy), *options])
    # words of each: its header and its fields. (40,000 nodes, each a left, a right and a number)
    for name, count, words in [("Main.Node", 40000, 4), ("Main.Account", 3100, 4), ("Main.Lazy", 5000, 2), ("Data.Map.Internal.Bin", 3100, 6)]:
        t = types.get(name, {})
        whose = "own" if name.startswith("Main") else "library"
        expect(f"{program}: {name}", (t.get("count"), t.get("bytes"), t.get("whose"), t.get("kind")) == (count, count * words * 8, whose, "value"), t)
    # (without the table the one of Long's is told from them by nothing)
    thunks = [t for n, t in types.items() if t["kind"] == "thunk" and t["count"] == (5000 if mapped else 5001) and n.startswith("Main.")]
    expect(f"{program}: what was put off", len(thunks) == 1 and thunks[0]["whose"] == "own", thunks)
    if mapped:
        expect(f"{program}: where it is made", thunks and "Types.hs:" in thunks[0]["made"], thunks)
    expect(f"{program}: functions kept", any(t["kind"] == "function" and t["count"] == 700 and n.startswith("Main.") for n, t in types.items()), sorted(types)[:40])
    # each node but the root is held by a node; each Lazy holds its thunk
    node = types.get("Main.Node", {}).get("key")
    expect(f"{program}: nodes in nodes", holds.get((node, node)) == 39999, holds.get((node, node)))
    if thunks:
        lazy = types.get("Main.Lazy", {}).get("key")
        expect(f"{program}: a thunk in each Lazy", holds.get((lazy, thunks[0]["key"])) == 5000, holds.get((lazy, thunks[0]["key"])))
    expect(f"{program}: rooms", len(rooms) >= 3, rooms)
    # what is built into the language is in the module a program has it from, and what GHC makes for itself is said in words
    built_in = {n for n, t in types.items() if t["key"] in ("ByteArray", "MVar", "Array", "IORef, STRef (MutVar)", "weak pointer")}
    expect(f"{program}: what is built in", len(built_in) == 5 and all(n.startswith("GHC.Exts.") for n in built_in), built_in)
    raw = [n for n, t in types.items() if not n or re.fullmatch(r"[A-Z]+(_[A-Z]+)*", t["key"]) or n.startswith("GHC's own (")]
    expect(f"{program}: no name of GHC's own source", not raw, raw)
# single objects: what they say, their fields, each found again (by its address, and by its mark as after a collection),
# and what holds them
def values(program, named):
    out = subprocess.run([hp, "index", "--after", "1500", "--values", named, program], capture_output=True, text=True, errors="replace").stdout
    rows, held = [], []
    for f in (line.split("\t") for line in out.split("\n")):
        if f[0] == "value":
            rows.append(dict(says=f[1], size=int(f[2]), fields=[]))
        elif f[0] == "field":
            rows[-1]["fields"].append(f)
        elif f[0] in ("again", "marked", "holders"):
            rows[-1][f[0]] = int(f[1])
        elif f[0] == "whole":
            rows[0].setdefault("whole", {})[f[1]] = (int(f[2]), int(f[3]), re.sub(r"\\(.)", lambda m: {"n": "\n", "t": "\t", "r": "\r"}.get(m[1], m[1]), f[4]))
        elif f[0] == "held-by":
            held.append(f)
    return rows, held


toy = sys.argv[-1]
rows, held = values(toy, "Main.Account")
expect("accounts", len(rows) == 20 and all(r["size"] == 32 and len(r["fields"]) == 3 for r in rows), rows[:1])
# (made as Account "somebody" i (i / 4): the pointer first, then the two numbers)
expect("an account's fields", all(float(r["fields"][2][2]) == int(r["fields"][1][2]) / 4 for r in rows), rows[:1])
expect("an account again", all(r["again"] and r["marked"] and r["holders"] == 1 for r in rows), [(r["again"], r["marked"], r["holders"]) for r in rows])
expect("what holds an account", len(held) == 1 and held[0][1].startswith("a Map of ") and held[0][2].endswith("Data.Map.Internal.Bin"), held)
rows, held = values(toy, "Main.Lazy")
expect("what isn't computed yet", len(rows) == 20 and all(r["says"] == "" and r["fields"][0][3] == "1" and r["fields"][0][2] == "" for r in rows), rows[:1])
if len(sys.argv) > 3:
    expect("and where it is made", rows and "Types.hs:" in rows[0]["fields"][0][5], rows[:1])
expect("nothing tells one from another: found by its address only", all(r["again"] and not r["marked"] for r in rows), rows[:2])
rows, held = values(toy, "Main.Node")
expect("a node again among 40,000", len(rows) == 20 and all(r["again"] and r["marked"] and r["holders"] == 1 for r in rows), rows[:2])
# values of which a cell has the beginning only, whole; and what tells nothing isn't said of an object
rows, held = values(toy, "Main.Long")
expect("a long one", len(rows) == 1, rows)
if rows:
    whole, cells = rows[0].get("whole", {}), {f[1]: f[2] for f in rows[0]["fields"]}
    note = "".join(f"line {i} \u00e9\n" for i in range(1, 101))
    for name, full, text in [("note", len(note), note), ("body", 800, "wort \u00e4\u20ac\n" * 100), ("raw", 1600, "GET / HTTP/1.1\r\n" * 100)]:
        expect(f"{name} whole", whole.get(name) == (full, len(text), text), whole.get(name))
    expect("a lazy Text whole", whole.get("pages", (0, 0, ""))[1:] == (1200, "abc " * 300), whole.get("pages"))
    items = whole.get("items", (0, 0, ""))
    expect("a list's items", items[0] == 1000 and items[2].startswith("[1,\n 2,\n 3,") and items[2].endswith("300,\n ... 1000 in all]"), items[2][-60:])
    table = whole.get("table", (0, 0, ""))
    expect("a Map, in the order of its keys", table[0] == 100 and table[2].split("\n") == [f'{i} -> Account "guest" {i} {i / 4}' for i in range(1, 101)], table[2][:200])
    expect("what is no text has none", cells.get("picture") == "400 bytes" and whole.get("picture", (0, 0, ""))[2] == "", (cells.get("picture"), whole.get("picture")))
    expect("a field says what it is", (cells.get("nobody"), cells.get("somebody"), cells.get("nothing"), cells.get("table")) == ("Nothing", "Just 100", "()", "a Map of 100"), cells)
    said = {f[1]: f[6] for f in rows[0]["fields"]}
    expect("a field's type as Haskell has it", said == {"note": "String", "body": "Text", "raw": "ByteString", "picture": "ByteString", "pages": "lazy Text", "items": "[Int]", "table": "Map", "nobody": "Maybe", "somebody": "Maybe", "nothing": "()", "later": ""}, said)
    expect("an object only what tells something", not re.search(r"Nothing|_|\(\)", rows[0]["says"]), rows[0]["says"])
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
