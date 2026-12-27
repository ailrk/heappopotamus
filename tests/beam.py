#!/usr/bin/env python3
"""beam.py OBJECTS ERL DIR: the BEAM's heaps by type (runtimes/beam.c), against what Erlang says of itself. The program is
toys/erlang/shop.erl, compiled into DIR; OBJECTS is tests/asked.c. Prints what is wrong; exits 1 if anything is."""
import os, re, subprocess, sys

objects, erl, where = sys.argv[1:4]
says = os.path.join(where, "shop-says")
wrong = []


def expect(what, ok, got=""):
    if not ok:
        wrong.append(f"{what}: {str(got)[:500]}")


def ask(*asks, mode="none", ms=5000):
    if os.path.exists(says):
        os.remove(says)
    r = subprocess.run([objects, "beam", str(ms), *asks, "--", erl, "-noshell", "-pa", where, "-s", "shop", "main", mode],
                       capture_output=True, text=True, env=dict(os.environ, SHOP_SAYS=says, ASAN_OPTIONS="detect_leaks=0"))
    expect("the asker itself", r.returncode == 0 and "Sanitizer" not in r.stderr and "runtime error" not in r.stderr, r.stderr[-1500:])
    own = {}
    for line in open(says) if os.path.exists(says) else []:
        f = line.split()
        if f[0] == "process":
            own[f[1]] = dict(messages=int(f[2]), memory=int(f[3]), total=int(f[4]), heap=int(f[5]))
        elif f[0] in ("memory", "atoms"):
            own[" ".join(f[:-1])] = int(f[-1])
        elif f[0] == "table":
            own[f[1]] = (int(f[2]), int(f[3]))
    return r.stdout, own


def counted(text):
    """each answer to `types`: {type: (count, bytes, whose)}, {(from, to): count}, {room: bytes}, unread"""
    for part in text.split("end\n")[:-1]:
        f = [l.split("\t") for l in part.split("\n")]
        yield ({l[1]: (int(l[2]), int(l[3]), int(l[4])) for l in f if l[0] == "type"}, {(l[1], l[2]): int(l[3]) for l in f if l[0] == "link"},
               {l[1]: int(l[2]) for l in f if l[0] == "room"} | {l[1] + "?": l[3] for l in f if l[0] == "room"}, next(int(l[1]) for l in f if l[0] == "unread"))


# ---- so many of each ----
out, own = ask("types", "wait", "300", "types")
answers = list(counted(out))
expect("it answers", len(answers) == 2, out[:300])
if len(answers) < 2 or not own:
    print("\n".join(wrong))
    sys.exit(1)
types, links, rooms, unread = answers[-1]
many = lambda key: types.get(key, (0, 0, 0))[0]
size = lambda key: types.get(key, (0, 0, 0))[1]
for key, n in (("stock|{item,_,_,_}", 500), ("till|messages waiting", 300), ("till|{sale,_,_}", 300), ("shop:clerk/1|processes", 40),
               ("shop:clerk/1|#{id, name}", 1000), ("cutter|large binaries, a small part of them used", 100), ("cutter|binaries", 100),
               ("archive|large binaries", 10), ("table orders|{order,_,_,_}", 2000), ("table orders|floats", 2000), ("stock|lists", 1), ("archive|{twin,_,_}", 2)):
    expect(f"{n} of {key}", many(key) == n, types.get(key))
expect("a binary is as large as it is", size("cutter|large binaries, a small part of them used") == 100 * (65536 + 32) and
       size("archive|large binaries") == 10 * (100000 + 32), size("archive|large binaries"))
# each of these has collected and then waits, so that its heap is what it holds, and its stack
for name in ("stock", "cutter", "archive", "rules"):
    inside = sum(b for k, (n, b, w) in types.items() if k.startswith(name + "|") and "large binaries" not in k and k != name + "|processes")
    stack = size(name + "|processes") - 760
    expect(f"what {name} holds is its heap, to the word", inside == own[name]["heap"] * 8 or inside + stack == own[name]["heap"] * 8,
           (inside, stack, own[name]))
    expect(f"{name}'s record is as large as Erlang has it", own[name]["memory"] - own[name]["total"] == 760, own[name])
expect("the messages waiting are as many as Erlang says", many("till|messages waiting") == own["till"]["messages"], own["till"])
table = sum(b for k, (n, b, w) in types.items() if k.startswith("table orders|"))
expect("the table is as large as Erlang says", own["orders"] == (2000, table), (own["orders"], table))
# each kind of table, larger than what it begins with: all of its rows, and none of what it says is missing
kinds = [k for k in own if k.startswith("t_")]
expect("there are tables of each kind", len(kinds) == 11, kinds)
for name in kinds:
    rows, bytes_ = own[name]
    found = many(f"table {name}|{{row,_,_}}") + many(f"table {name}|rows, compressed")
    expect(f"all {rows} rows of {name}", found == rows and not many(f"table {name}|rows not looked at"), {k: v for k, v in types.items() if k.startswith(f"table {name}|")})
    here = sum(b for k, (n, b, w) in types.items() if k.startswith(f"table {name}|"))
    expect(f"{name} is about as large as Erlang says", here <= bytes_ and here > 0.6 * bytes_, (here, bytes_))
# ---- what leads to what ----
for pair, n in ((("stock|lists", "stock|{item,_,_,_}"), 500), (("stock|{item,_,_,_}", "stock|binaries"), 500), (("till|messages waiting", "till|{sale,_,_}"), 300),
                (("cutter|binaries", "cutter|large binaries, a small part of them used"), 100),
                (("table orders|pairs", "table orders|{order,_,_,_}"), 2000), (("table orders|{order,_,_,_}", "table orders|floats"), 2000)):
    expect(f"{pair[0]} leads to {pair[1]} {n} times", links.get(pair) == n, links.get(pair))
# ---- whose ----
theirs = {k.split("|")[0] for k, (n, b, w) in types.items() if w == 0}
expect("the program's own are the shop's, and no other", theirs == {"stock", "till", "shop:clerk/1", "cutter", "archive", "rules", "desk", "shop, started with a fun", "table orders"} | {f"table {k}" for k in own if k.startswith("t_")}, theirs)
expect("OTP's are a library's", types.get("kernel_sup|processes", (0, 0, 9))[2] == 1 and types.get("init|processes", (0, 0, 9))[2] == 1)
near = lambda a, b, part: abs(a - b) <= part * b
expect("code is about as much as Erlang says", near(rooms.get("code", 0), own["memory code"], 0.3), (rooms.get("code"), own["memory code"]))
# (of atoms Erlang counts the tables and the letters, and not each one's record)
expect("as many atoms, and more memory than their tables", rooms.get("atoms?", "").startswith(f"{own['atoms']} names") and
       own["memory atom"] < rooms.get("atoms", 0) < 4 * own["memory atom"], (rooms.get("atoms?"), own["atoms"], rooms.get("atoms"), own["memory atom"]))
tables = sum(b for k, (n, b, w) in types.items() if k.startswith("table "))
expect("and all the tables", near(tables, own["memory ets"], 0.1), (tables, own["memory ets"]))
binaries = sum(b for k, (n, b, w) in types.items() if "large binaries" in k)
expect("and all the large binaries", near(binaries, own["memory binary"], 0.1), (binaries, own["memory binary"]))
expect("next to nothing is left unread", unread < 100000, unread)

# ---- one that keeps more and more, and one that doesn't: at work, looked at again and again ----
for mode in ("none", "leak"):
    out, _ = ask(*["types", "wait", "50"] * 60, mode=mode, ms=4000)
    looks = [t for t, l, r, u in counted(out)]
    visits = [t.get("desk|{visit,_,_,_}", (0, 0, 0))[0] for t in looks]
    expect(f"{mode}: sixty answers", len(looks) == 60, len(looks))
    if mode == "leak":
        expect("the leak grows, and never shrinks", all(a <= b for a, b in zip(visits, visits[1:])) and visits[-1] > visits[0] + 1000, visits)
    else:
        expect("where nothing is kept there is one at most", max(visits) <= 1, visits)
    for key in ("stock|{item,_,_,_}", "till|{sale,_,_}", "shop:clerk/1|#{id, name}", "table orders|{order,_,_,_}", "desk|processes"):
        ns = {t.get(key, (0, 0, 0))[0] for t in looks}
        expect(f"{mode}: {key} is there, and as many, in every one of them", len(ns) == 1 and 0 not in ns, ns)

# a big one that never rests, and one that takes its messages at once
out, _ = ask(*["types", "wait", "100"] * 8, mode="heavy", ms=6000)
looks = [t for t, l, r, u in counted(out)]
visits = [t.get("desk|{visit,_,_,_}", (0, 0, 0))[0] for t in looks]
expect("a large process that is always at work is seen as it is, not as it was", len(visits) == 8 and visits[0] > 100000 and
       all(a < b for a, b in zip(visits, visits[1:])), visits)
expect("one that takes messages all the time is there", all(t.get("bell|processes", (0, 0, 0))[0] == 1 for t in looks), [t.get("bell|processes") for t in looks])

# ---- single ones ----
out, _ = ask("values", "stock|{item,_,_,_}", "499", "5", "values", "shop:clerk/1|#{id, name}", "0", "1", "again", "stock|{item,_,_,_}", "again", "archive|{twin,_,_}", "again", "cutter|binaries", "held",
             "stock|{item,_,_,_}", "480", "held", "till|{sale,_,_}", "0", "values", "cutter|large binaries, a small part of them used", "99", "5",
             "values", "table orders|{order,_,_,_}", "1999", "5", "held", "table orders|floats", "0", "held", "stock|lists", "0", "values", "no|such", "0", "5",
             "values", "shop:clerk/1|processes", "39", "5", "values", "till|messages waiting", "299", "5", "again", "till|messages waiting",
             "values", "table orders|floats", "0", "1", "values", "rules|large binaries", "0", "50", "values", "rules|large binaries, a small part of them used", "0", "50",
             "values", "rules|funs of shop", "0", "100")
for what, pattern in (("the last of 500 items, and no more after it", r"^1 of them\nstock\|\{item,_,_,_\}  40 B  \{item,500,<<\"item-500\">>,50000\}\n  1 = item\n  2 = 500\n  3 = <<\"item-500\">>  -> stock\|binaries\n  4 = 50000\n"),
                      ("a map's fields by their keys", r"\n  id = \d+\n  name = <<\"customer\">>"),
                      ("one is found again, where it is and moved, and no other is given for it", r"\nagain\tsame\tfound elsewhere\tno other given for it\n"),
                      ("of two alike none is given for the other, though where it was it is found", r"\nagain\tsame\tnot found elsewhere\tno other given for it\n"),
                      ("binaries of one length are told apart by their bytes", r"no other given for it\nagain\tsame\tfound elsewhere\tno other given for it\n(?!again)"),
                      ("a list holds its 481st, and says that it is that one", r"\nheld by 1\n  stock\|lists  8000 B  .*\n    by its 481\n"),
                      ("a message is held by the queue it waits in", r"till\|\{sale,_,_\}  32 B .*\n(  .*\n)*held by 1\n    0 B  a message waiting for <0\.\d+\.0>"),
                      ("how much of a large binary is used", r"\n  bytes = 64 KB\n  of them used = 100 B\n  held by = <0\.\d+\.0>\n"),
                      ("a float as Erlang writes it, by what holds it", r"table orders\|floats  16 B  \d+\.[05]\n(?:  .*\n)?held by 1\n  table orders\|\{order,_,_,_\}.*\n    by its 3\n"),
                      ("a list held by its process's stack", r"held by \d\n(  .*\n)*    0 B  the stack of <0\.\d+\.0>"),
                      ("of a type that isn't there, none", r"\n0 of them\n"),
                      ("a message waiting, the last of 300, with what it says", r"\n1 of them\ntill\|messages waiting  40 B  \{sale,300,3000\}\n  message = \{sale,300,3000\}  -> till\|\{sale,_,_\}\n"),
                      ("and it is found again", r"\{sale,300,3000\}  -> till\|\{sale,_,_\}\nagain\tsame\t"),
                      ("a float's value", r"\ntable orders\|floats  16 B  (\d+\.[05])\n  value = \1\n"),
                      ("the binaries that are used whole", r"\n3 of them\n(rules\|large binaries  1032 B .*\n  bytes = 1000 B\n  of them used = 1000 B\n.*\n.*\n){3}"),
                      ("and apart the one that isn't", r"\n1 of them\nrules\|large binaries, a small part of them used  70032 B .*\n  bytes = 68 KB\n  of them used = 100 B\n"),
                      ("a process as a row", r"shop:clerk/1\|processes  760 B  <0\.\d+\.0>\n  is in = shop:keeper/1\n  messages waiting = 0\n  heap = \d+ B\n")):
    expect(what, re.search(pattern, out), out[-2500:] if "process" in what else out[:1500])
funs = re.findall(r"^rules\|funs of (\w+)  (\d+) B  .*\n((?:  .*\n)*)", out, re.M)
kept = [re.findall(r"^  keeps (\d+) = (.*?)(?:  -> .*)?$", f[2], re.M) for f in funs]
expect("a fun is told with what it keeps, and nothing that lies behind it", len(funs) == 65 and sorted(k[0][1] for k in kept if len(k) == 1) == sorted(map(str, range(1, 61))) and
       sorted(k[1][1] for k in kept if len(k) == 2) == [f"{i}000" for i in range(1, 6)], (len(funs), kept[:70]))
if wrong:
    print("\n".join(wrong))
    sys.exit(1)
