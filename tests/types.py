#!/usr/bin/env python3
"""types.py HEAPPOPOTAMUS TOY [MAPPED]: a Haskell heap by type, where the numbers are known (toys/hs/Types.hs; MAPPED: the
same built with -finfo-table-map, which says where a thunk is made). Prints what is wrong; exits 1 if anything is."""
import os, subprocess, sys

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
    for name, count, words in [("Main.Node", 40000, 4), ("Main.Account", 3000, 4), ("Main.Lazy", 5000, 2), ("Data.Map.Internal.Bin", 3000, 6)]:
        t = types.get(name, {})
        whose = "own" if name.startswith("Main") else "library"
        expect(f"{program}: {name}", (t.get("count"), t.get("bytes"), t.get("whose"), t.get("kind")) == (count, count * words * 8, whose, "value"), t)
    thunks = [t for n, t in types.items() if t["kind"] == "thunk" and t["count"] == 5000 and n.startswith("Main.")]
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
        elif f[0] == "held-by":
            held.append(f)
    return rows, held


toy = sys.argv[-1]
rows, held = values(toy, "Main.Account")
expect("accounts", len(rows) == 20 and all(r["size"] == 32 and len(r["fields"]) == 3 for r in rows), rows[:1])
# (made as Account "somebody" i (i / 4): the pointer first, then the two numbers)
expect("an account's fields", all(float(r["fields"][2][2]) == int(r["fields"][1][2]) / 4 for r in rows), rows[:1])
expect("an account again", all(r["again"] and r["marked"] and r["holders"] == 1 for r in rows), [(r["again"], r["marked"], r["holders"]) for r in rows])
expect("what holds an account", len(held) == 1 and held[0][1].startswith("Bin ") and held[0][2].endswith("Data.Map.Internal.Bin"), held)
rows, held = values(toy, "Main.Lazy")
expect("what isn't computed yet", len(rows) == 20 and all(r["says"] == "Lazy _" and r["fields"][0][3] == "1" and r["fields"][0][2] == "" for r in rows), rows[:1])
if len(sys.argv) > 3:
    expect("and where it is made", rows and "Types.hs:" in rows[0]["fields"][0][5], rows[:1])
expect("nothing tells one from another: found by its address only", all(r["again"] and not r["marked"] for r in rows), rows[:2])
rows, held = values(toy, "Main.Node")
expect("a node again among 40,000", len(rows) == 20 and all(r["again"] and r["marked"] and r["holders"] == 1 for r in rows), rows[:2])
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
