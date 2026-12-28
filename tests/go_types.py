#!/usr/bin/env python3
"""go_types.py HEAPPOPOTAMUS TOY NODWARF: a Go heap by type, where the numbers are known (toys/go/toy.go; NODWARF: the same
without debug info, where the program's variables can't tell what they point to). Prints what is wrong; exits 1 if anything is."""
import datetime, os, subprocess, sys

hp, toy, bare = sys.argv[1:4]
wrong = []


def expect(what, true, shown=""):
    if not true:
        wrong.append(f"{what}: {shown!r}")


def ask(*args):
    return [l.split("\t") for l in subprocess.run([hp, "index", "--after", "1500", *args], capture_output=True, text=True, errors="replace").stdout.split("\n")]


def heap(program):
    types, holds = {}, {}
    for f in ask("--types", program):
        if f[0] == "type" and len(f) == 11:
            types[f"{f[7]}.{f[8]}".lstrip(".")] = dict(whose=f[1], kind=f[2], count=int(f[3]), bytes=int(f[4]), key=f[10])
        elif f[0] == "holds" and len(f) == 4:
            holds[f[2], f[3]] = int(f[1])
    return types, holds


def values(program, named):
    """each: what it says, its fields as name -> (what it says, whose key it leads to); and what holds the first"""
    found, held = [], []
    for f in ask("--values", named, program):
        if f[0] == "value":
            found.append((f[1], {}))
        elif f[0] == "field":
            found[-1][1][f[1]] = (f[2], f[4])
        elif f[0] == "again":
            expect(f"{named}: found again", f[1] == "1", found[-1])
        elif f[0] == "held-by":
            held.append(f[2] or f[1])
    return found, held


types, holds = heap(toy)
# what the toy makes: so many, and so many bytes of each (the size Go gives them)
for name, count, size, whose in [("main.Person", 300, 48, "own"), ("main.Record", 50, 640, "own"), ("main.Tree", 200, 24, "own"), ("main.Coin", 130, 4, "own"),
                                 ("map[string]*main.Person", 1, 0, "own"), ("[]int64", 1, 802816, "library"), ("[]*main.Record", 1, 512, "own")]:
    t = types.get(name, {})
    expect(name, (t.get("count"), t.get("whose")) == (count, whose) and (not size or t["bytes"] == count * size), t)
# 300 lists of friends and the list of all; what `append` left behind is said apart
friends = types.get("[]*main.Person", {})
dropped = next((int(f[1]) for f in ask("--types", toy) if f[0] == "room" and f[2].startswith("dropped")), 0)
expect("lists of Persons", friends.get("count") == 301 and dropped >= 3000, (friends, dropped))
expect("texts", types.get("string", {}).get("count", 0) >= 450, types.get("string"))
key = lambda name: types.get(name, {}).get("key")
expect("each Record but the first leads to one, and the list to all", holds.get((key("main.Record"), key("main.Record"))) == 49
       and holds.get((key("[]*main.Record"), key("main.Record"))) == 50, (holds.get((key("main.Record"), key("main.Record"))), holds.get((key("[]*main.Record"), key("main.Record")))))
expect("199 Trees hang on another", holds.get((key("main.Tree"), key("main.Tree"))) == 199, holds.get((key("main.Tree"), key("main.Tree"))))

people, held = values(toy, "main.Person")
first = next((f for _, f in people if f.get("Name", ("",))[0] == '"person-0"'), {})
expect("a Person's fields", first.get("Age", ("",))[0] == "20" and first.get("Friends", ("", ""))[1] == key("[]*main.Person"), people[:2])
expect("who holds a Person: the list, the map, a friend", key("[]*main.Person") in held and key("map[string]*main.Person") in held, held)
(says, entries), = values(toy, "map[string]*main.Person")[0] or [("", {})]
expect("the map and its entries", says == "300 entries" and len(entries) == 16 and all(n.startswith('"person-') and to == key("main.Person") for n, (_, to) in entries.items()), (says, entries))
records = values(toy, "main.Record")[0]
expect("a Record's fields", any(f.get("ID", ("",))[0] == "7" and f["Label"][0] == '"record-7"' and f["Next"][1] == key("main.Record") for _, f in records), records[:1])

closure = next((n for n, t in types.items() if t["kind"] == "function" and n.startswith("main.main.func")), "")
held = values(toy, closure)[0] if closure else []
expect("a closure, by its function, and what it holds", len(held) == 1 and held[0][1].get("oldest", ("", ""))[1] == key("main.Person"), (closure, held))

guests, held = values(toy, "main.Guest")
coins = values(toy, "main.Coin")[0]
expect("Coins, several in one block, each by itself", sorted(int(f["Cents"][0]) for _, f in coins)[:3] in ([0, 1, 2], [1000, 1001, 1002]) or len({f["Cents"][0] for _, f in coins}) == len(coins) == 20, coins)
fields = guests[0][1] if guests else {}
now, seen = datetime.datetime.now(datetime.timezone.utc), fields.get("Now", ("",))[0]
expect("times: long ago, now, none", fields.get("Came", ("",))[0] == "1969-07-20 20:17:40.250 UTC" and fields.get("Goes", ("",))[0] == "no time yet"
       and abs((datetime.datetime.strptime(seen + "+0000", "%Y-%m-%d %H:%M:%S.%f UTC%z") - now).total_seconds()) < 60, fields)
expect("what only a stack holds, and that it does", len(guests) == 1 and len(held) == 1 and "goroutine" in held[0], (guests, held))
_, held = values(toy, "[]*main.Record")
expect("a variable that holds one, by its name", held == ["the variable main.records"], held)

# without debug info: what says its type, and what hangs on that
types, _ = heap(bare)
for name, count in [("main.Person", 300), ("main.Record", 50)]:
    expect(f"without debug info: {name}", types.get(name, {}).get("count") == count, types.get(name))
expect("without debug info: a map's entries, though not the map", types.get("parts of a map[string]*main.Person", {}).get("bytes", 0) > 300 * 24, sorted(types))
# and the map says why less is known, only there
said = lambda program: any("Without debug info" in f[-1] for f in ask("--by-type", program))
expect("without debug info: that it is said", said(bare) and not said(toy), (said(bare), said(toy)))
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
