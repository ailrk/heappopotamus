#!/usr/bin/env python3
"""c_types.py HEAPPOPOTAMUS TOYS CC DIR: a C program's heap by type, from its debug info (`index --types`, `--values`):
toys/census.c, built in DIR without optimizing and with it, with DWARF 4 and 5. So many of each type as it makes, their
bytes, what points to what; single ones with their fields, each found again, and who holds one. And without debug info
it says so. Prints what was wrong; exits 1 if anything was."""
import os, subprocess, sys

hp, toys, cc, folder = sys.argv[1:5]
wrong = []

def index(program, *what):
    out = subprocess.run([hp, "index", "--after", "700", *what, program], capture_output=True, timeout=60).stdout
    return [line.split("\t") for line in out.decode(errors="replace").split("\n")]

def bare_key(key):
    """a type's key without what tells two of one name apart"""
    return "/".join(key.split("/")[:2])

# type -> how many, in how many bytes (None: any)
SURE = {"Shelf": (70, 70 * 16), "Book": (200, 200 * 32), "Loan": (50, 50 * 40), "Ring": (1, 16), "Slot": (100, 2400),
        "begins with Packet": (30, sum(8 + 40 + i for i in range(30))),
        "char[]": (200, sum(4 + len(f"book number {i}") + 1 for i in range(200)))}

for level in ("-O0", "-O2"):
    for version in ("-gdwarf-4", "-gdwarf-5"):
        name = f"{cc} {level} {version}"
        program = os.path.join(folder, "census")
        subprocess.run([cc, "-std=c11", "-D_GNU_SOURCE", level, version, os.path.join(toys, "census.c"), "-o", program], check=True,
                       stderr=subprocess.DEVNULL)
        rows = index(program, "--types")
        types = {r[8]: r for r in rows if r[0] == "type"}
        for want, (count, size) in SURE.items():
            r = types.get(want)
            if not r or int(r[3]) != count or int(r[4]) != size:
                wrong.append(f"{name}: {want}: {r[3:5] if r else 'not there'}, not {count} in {size}")
        blobs = types.get("main") # nobody says what these are: told by who made them
        if not blobs or blobs[2] != "unknown" or int(blobs[3]) != 40:
            wrong.append(f"{name}: what is of no type: {blobs}")
        links = {(bare_key(r[2]), bare_key(r[3])): int(r[1]) for r in rows if r[0] == "holds"}
        for pair, n in {("Book/32", "Shelf/16"): 200, ("Book/32", "char[]/1"): 200, ("Book/32", "Loan/40"): 50,
                        ("Ring/16", "Slot/24"): 1, ("Shelf/16", "Shelf/16"): 19}.items():
            if links.get(pair) != n:
                wrong.append(f"{name}: {pair[0]} to {pair[1]}: {links.get(pair)}, not {n}")
        rows = index(program, "--values", "Book")
        values = [r for r in rows if r[0] == "value"]
        fields = {r[1]: r[2] for r in rows[1:7] if r[0] == "field"}
        if len(values) != 20 or fields.get("title") != '"book number 0"' or fields.get("lent") != "1":
            wrong.append(f"{name}: the first Book: {len(values)} of them, {fields}")
        again = [r for r in rows if r[0] in ("again", "marked")]
        if len(again) != 40 or any(r[1] != "1" for r in again):
            wrong.append(f"{name}: found again: {[r[1] for r in again]}")
        held = [r for r in index(program, "--values", "Loan") if r[0] == "held-by"]
        if len(held) != 1 or bare_key(held[0][2]) != "Book/32":
            wrong.append(f"{name}: who holds the first Loan: {held}")
        held = [r for r in index(program, "--values", "Ring") if r[0] == "held-by"]
        if len(held) != 1 or held[0][1] != "the variable ring":
            wrong.append(f"{name}: who holds the Ring: {held}")
        text = [r for r in index(program, "--values", "char[]") if r[0] == "value"]
        if not text or text[0][1] != '"book number 0"':
            wrong.append(f"{name}: the first text: {text[:1]}")

# What may be taken for something it isn't (toys/traps.c). A wrong name is worse than none: what can't be known is told by
# who made it
TRAPS = [("begins with Head", 50), ("Task", 15), ("Job", 16), ("Vec", 25), ("Row", 18), ("Cat", 20), ("Dog", 20), ("Item", 40),
         ("Edge", 100), ("Pt", 50), ("state", 17), ("state", 19), ("Ent", 90), ("Ent *[]", 1), ("Tok", 32)]
for level in ("-O0", "-O2"):
    name = f"traps, {cc} {level}"
    program = os.path.join(folder, "traps")
    subprocess.run([cc, "-std=gnu11", "-w", level, "-g", os.path.join(toys, "traps.c"), os.path.join(toys, "traps_other.c"),
                    "-o", program], check=True, stderr=subprocess.DEVNULL)
    rows = [r for r in index(program, "--types") if r[0] == "type"]
    has = [(r[8], int(r[3])) for r in rows if r[2] not in ("unknown", "bytes")]
    for want in TRAPS:
        if want in has:
            has.remove(want)
        else:
            wrong.append(f"{name}: {want[0]} x{want[1]}: {[h for h in has if h[0] == want[0]] or 'not there'}")
    # (of these one or two may be seen by a variable of main's; more would be a guess)
    for what, n in has:
        if n > 2 or what not in ("New", "Circle", "Label", "Node", "Name", "Old"):
            wrong.append(f"{name}: {what} x{n}, which it is not")

for level in ("-O0", "-O2"):
    name = f"more traps, {cc} {level}"
    subprocess.run([cc, "-std=gnu11", "-w", level, "-g", os.path.join(toys, "traps_more.c"), "-o", program], check=True,
                   stderr=subprocess.DEVNULL)
    rows = index(program, "--types")
    has = {r[8]: int(r[3]) for r in rows if r[0] == "type" and r[2] != "unknown"}
    if has.get("Open") != 5 or has.get("Same") != 3 or set(has) - {"Open", "Same", "Lost"}:
        wrong.append(f"{name}: {has}")
    if has.get("Lost") and [r for r in index(program, "--types", "--values", "Lost") if r[0] == "held-by"]:
        wrong.append(f"{name}: a variable of a block that has ended holds something")

# a struct and the text of its name, made by one function and just as big
for level in ("-O0", "-O2"):
    subprocess.run([cc, "-std=gnu11", "-w", level, "-g", os.path.join(toys, "twins.c"), "-o", program], check=True,
                   stderr=subprocess.DEVNULL)
    for rate in ("0", "100", "1000"):  # (at work each address goes from one to the next)
        out = subprocess.run([hp, "index", "--after", "1200", "--types", program, rate], capture_output=True, text=True).stdout
        has = {r[8]: int(r[3]) for r in (l.split("\t") for l in out.split("\n")) if r[0] == "type"}
        names = ("Apple", "Brick", "Coin", "char[]")
        if (rate == "0" and any(has.get(n) != 300 for n in names)) or any(n > 302 for k, n in has.items() if k in names):
            wrong.append(f"twins, {cc} {level}, {rate}/ms: {has}")

bare = os.path.join(folder, "census-bare")
subprocess.run([cc, "-std=c11", "-D_GNU_SOURCE", "-O1", os.path.join(toys, "census.c"), "-o", bare], check=True)
said = [r[0] for r in index(bare, "--types") if r[0].startswith("types")]
if said != ["types: it has no debug info (cc -g), and no runtime that says its types"]:
    wrong.append(f"without debug info: {said}")

print("\n".join(wrong), end="")
sys.exit(1 if wrong else 0)
