#!/usr/bin/env python3
"""types_dotnet.py HEAPPOPOTAMUS OBJECTS DOTNET TYPES.dll LOG: a .NET heap by type, where the numbers are known (toys/dotnet-types), at rest
and while the program allocates, leaks and collects, with a workstation's collector and a server's; and single objects of it, by
tests/objects.c. Prints what is wrong; exits 1 if anything is."""
import os, re, subprocess, sys

hp, objects, dotnet, toy, log = sys.argv[1:]
wrong = []
# (tests/objects.c and the plugin it loads are built with the sanitizers, both: OBJECTS_RUNTIMES says where that one is)
OBJECTS = os.environ | {"ASAN_OPTIONS": "detect_leaks=0"} | ({"HEAPPOPOTAMUS_RUNTIMES": os.environ["OBJECTS_RUNTIMES"]} if "OBJECTS_RUNTIMES" in os.environ else {})
LIB = "System.Private.CoreLib!"


def expect(what, true, shown=""):
    if not true:
        wrong.append(f"{what}: {str(shown)[:300]!r}")


def heap(after, how, server):
    env = os.environ | {"DOTNET_gcServer": server}
    out = subprocess.run([hp, "index", "--after", str(after), "--types", dotnet, toy, *how], capture_output=True, text=True, errors="replace", env=env).stdout
    types, holds, unread = {}, {}, None
    for f in (line.split("\t") for line in out.split("\n")):
        if f[0] == "type" and len(f) == 11:
            types[f[10]] = dict(whose=f[1], kind=f[2], count=int(f[3]), bytes=int(f[4]), young=int(f[5]), module=f[7], name=f[8])
        elif f[0] == "holds" and len(f) == 4:
            holds[f[2], f[3]] = int(f[1])
        elif m := re.match(r"types of \.NET: .* (\d+) bytes not read", f[0]):
            unread = int(m[1])
    return types, holds, unread


# its namespace and name, whose, how many, bytes of each: header, MethodTable, fields
KNOWN = [("Types!Shop.Node", "Shop", "Node", "own", 40000, 40), ("Types!Shop.Account", "Shop", "Account", "own", 3000, 88),
         ("Types!Shop.Savings", "Shop", "Savings", "own", 500, 112), ("Types!Shop.Pair<string, int>", "Shop", "Pair<string, int>", "own", 700, 32),
         ("Types!Shop.Pair<Shop.Node, Shop.Point>.Inner", "Shop", "Pair<Node, Point>.Inner", "own", 60, 24), ("Types!Shop.Point[]", "Shop", "Point[]", "own", 1, 24024),
         ("Types!Shop.Kept", "Shop", "Kept", "own", 1, 24), (LIB + "int[,]", "", "int[,]", "library", 30, 104), (LIB + "long[]", "", "long[]", "library", 1, 400024),
         (LIB + "System.Collections.Generic.Dictionary<int, Shop.Account>", "System.Collections.Generic", "Dictionary<int, Account>", "library", 1, 80)]
ASYNC = LIB + "System.Runtime.CompilerServices.AsyncTaskMethodBuilder<int>.AsyncStateMachineBox<Types.<Waits>d__0>"
for how in ((), ("leak",), ("work",)):
    for server in "01":
        said = " ".join([*how, "server"[:6 * int(server)]])
        types, holds, unread = heap(2500, how, server)
        for key, module, name, whose, count, size in KNOWN:
            t = types.get(key, {})
            expect(f"{said} {key}", (t.get("module"), t.get("name"), t.get("whose"), t.get("count"), t.get("bytes")) == (module, name, whose, count, count * size), t)
        t = types.get(ASYNC, {})
        expect(f"{said} what waits in an await", (t.get("whose"), t.get("name"), t.get("count")) == ("own", "Types.Waits, async", 25), t)
        node, string = "Types!Shop.Node", LIB + "string"
        # all but the root in a node; in each account its owner, and the label of its place, a struct inside it
        expect(f"{said} nodes in nodes", holds.get((node, node)) == 39999, holds.get((node, node)))
        expect(f"{said} strings in accounts", holds.get(("Types!Shop.Account", string)) == 6000, holds.get(("Types!Shop.Account", string)))
        expect(f"{said} strings in an array of structs", holds.get(("Types!Shop.Point[]", string)) == 1000, holds.get(("Types!Shop.Point[]", string)))
        expect(f"{said} nothing unread", unread is not None and unread < 4096, unread)
        if how:
            expect(f"{said} what is only just made is told apart", types.get("Types!Shop.Order", {}).get("young", 0) > 0, types.get("Types!Shop.Order"))


def one(key, n, *how):
    r = subprocess.run([objects, "dotnet", log, key, str(n), dotnet, toy, *how], capture_output=True, text=True, errors="replace", env=OBJECTS)
    expect(f"objects of {key}", not re.search("ERROR|runtime error", r.stderr), r.stderr)
    rows = [line.split("\t") for line in r.stdout.split("\n")]
    # those of the first object
    ends = next((i for i, f in enumerate(rows) if f[0] == "object" and f[1] == "1"), len(rows))
    return {f[1]: f[4] for f in rows[:ends] if f[0] == "field"}, rows


fields, rows = one("Types!Shop.Account", 2)
expect("an account's fields", fields == {"Owner": '"owner-0"', "Number": "0", "Balance": "0.0", "Kind": "Checking", "Place.X": "0", "Place.Label": '"place-0"', "Place.Y": "0.5",
                                         "Extra": "0", "Open": "true", "Letter": "'x'", "Limit": "5"}, fields)
expect("who holds it", any(f[0] == "held" and "Dictionary<int, Shop.Account>.Entry[]" in f[1] and f[2] == "[0].value" for f in rows), rows[-6:])
# the number of the collection is the runtime's own
said = re.findall(r"collections (\d+)", open(log).read())
expect("the collection's number", said and {(int(f[2]) - 1) >> 2 for f in rows if f[0] == "object"} == {int(said[0])}, (said[:2], rows[1][:3]))
fields, rows = one("Types!Shop.Savings", 1)
expect("a decimal and a date", (fields.get("Rate"), fields.get("Since")) == ("1.25", "2020-01-02"), fields)
expect("a static field holds it", any(f[0] == "held" and not f[1] and "static field" in f[3] for f in rows), rows[-6:])
fields, rows = one("Types!Shop.Dog", 1)
expect("each kind of field", fields == {"Animal.id": "1", "Dog.id": "2", "Somewhere.X": "9", "Somewhere.Label": '"there"', "Somewhere.Y": "0.0", "Nowhere": "null", "Maybe": "Savings",
       "No": "null", "Marks": "Old | Tame", "Paws[0]": "0", "Paws[1]": "10", "Paws[2]": "20", "Paws[3]": "30", "Half": "1.5", "Letter": "'é'", "Not": "NaN", "Much": "Infinity",
       "Pair.key": '"one"', "Pair.value": "1", "Tuple.Item1": "3", "Tuple.Item2": '"three"', "Guid": "00112233-4455-6677-8899-aabbccddeeff", "Time": "1:30:00.000",
       "Long": '"' + "a🦛é" * 15 + '"...'}, fields)
expect("a text whole", ["whole", "Long", "308", "308"] in [f[:4] for f in rows] and "the end" in str(rows), [f for f in rows if f[0] == "whole"])
fields, rows = one(LIB + "System.Collections.Generic.Dictionary<int, Shop.Account>", 1)
expect("a Dictionary's items", list(fields)[:2] == ["[0]", "[1]"] and fields.get("...") == "and 2936 more", list(fields)[:3])
fields, rows = one(LIB + "int[,]", 1)
expect("an array of two dimensions", list(fields)[4:6] == ["[0, 4]", "[1, 0]"] and len(fields) == 15, list(fields))
fields, rows = one(LIB + "string", 60, "leak")
first = {f[1]: f[4] for f in rows if f[0] == "object"}
again = {f[1]: f[4] for f in rows if f[0] == "again"}
expect("found again it is the same", len(again) > 20 and all(first[i] == x for i, x in again.items()), again)
# one that only leads to others is known again by what those say; and who holds it is not lost by a collection
for how in ((), ("leak",), ("work",)):
    fields, rows = one("Types!Shop.Box<Shop.Box<string>>", 50, *how)
    again = [f for f in rows if f[0] == "again"]
    expect(f"boxes in boxes found again {how}", len(again) == 50, (len(again), rows[1][:4]))
    later = [f[1:] for f in rows if f[0] == "later"]
    expect(f"its holder a while later {how}", ["Types!Shop.Box<Shop.Box<string>>[]", "[0]", "50 of them"] in later, later)
# its .deps.json is found, however the program was named
told = subprocess.run([hp, "index", "--after", "2000", "--by-type", dotnet, os.path.relpath(toy)], capture_output=True, text=True, errors="replace").stdout
expect("its .deps.json is found", "There is no .deps.json" not in told and "Shop" in told, [l for l in told.split("\n") if "deps.json" in l][:2])
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
