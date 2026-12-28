#!/usr/bin/env python3
"""by_line.py HEAPPOPOTAMUS PROGRAM PROGRAM_WITH_MAP [PYTHON]: by call site of a program whose runtime makes its objects: the
modules, and in them the lines that made what is there. The boxes of the modules and what they weigh are the same without the
language's debug info; it adds the lines (toys/hs/Types.hs, built without GHC's table of places and with it; for Python a
program of its own, without tracemalloc and with it). Prints what is wrong; exits 1 if anything is."""
import os, re, subprocess, sys, tempfile, time

hp, plain, mapped = sys.argv[1:4]
python = sys.argv[4] if len(sys.argv) > 4 else None
T, NL = "\t", "\n"
wrong = []
opened = {}  # (a box of a line or of what none is known of, a tab): its first page
folder = tempfile.mkdtemp()


def expect(what, ok, got=""):
    if not ok:
        wrong.append(f"{what}: {str(got)[:400]!r}")


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)


def seen(program, *args, until, **env):
    """its boxes (id: parent, name, label, tabs, place), the same three looks later, and the pages asked for"""
    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=folder, **env))

    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        return p.stdout.read(int(p.stdout.readline().split(b"\t")[1])).decode(errors="replace")

    def look():
        time.sleep(0.6)
        ask("refresh", NL + T.join(["0", "0", "30000", "30000", "20", "", "150"]))
        boxes = {}
        for f in (l.split(T) for l in ask("index-delta", "0").split(NL)):
            if f[0] == "n":
                boxes[f[1]] = {"in": f[2], "name": unescape(f[7]), "label": "", "tabs": "", "at": ""}
            elif f[0] == "l" and f[1] in boxes:
                boxes[f[1]]["label"] = unescape(f[3])
            elif f[0] == "a" and f[2] == "tabs" and f[1] in boxes:
                boxes[f[1]]["tabs"] = unescape(f[3])
            elif f[0] == "b" and f[1] in boxes:
                boxes[f[1]]["at"] = T.join(f[2:6])
        return boxes

    def page(id, tab):
        f = ask("files", T.join([id, "1", tab])).rstrip(NL).split(T)
        return unescape(f[2]) if len(f) > 2 else ""

    ask("open", T.join([os.path.abspath(program), "site", *args]))
    boxes = {}
    for _ in range(60):
        boxes = look()
        if any(until in b["name"] for b in boxes.values()):
            break
    for _ in range(3):
        later = look()
    pages = {id: page(id, "made") for id in boxes if id.startswith("line/")}
    pages.update({id: page(id, "values") for id in boxes if id.startswith("site-")})
    opened.update({(id, tab): page(id, tab) for id in boxes if id.startswith("line/") or id.endswith("/?") for tab in ("bytes", "values")})
    p.stdin.write(b"quit\t0\n")
    p.stdin.close()
    p.wait(20)
    return boxes, later, pages


def number(name):
    return int(re.search(r"  x([\d,]+)  ", name).group(1).replace(",", ""))


def compare(what, without, having, own):
    """the same modules, of the same size, whether the lines are known or not"""
    modules = [{id: b["name"] for id, b in boxes.items() if b["in"] == "." and id.startswith("made/own/")} for boxes in (without, having)]
    expect(f"{what}: the program's modules are the same", modules[0] == modules[1] and f"made/own/{own}" in modules[0], modules)
    lines = [sorted(id for id, b in boxes.items() if id.startswith("line/")) for boxes in (without, having)]
    expect(f"{what}: lines without debug info", not lines[0], lines[0])
    expect(f"{what}: no lines with it", lines[1])
    count = [sum(number(b["name"]) for b in boxes.values() if b["in"] == f"made/own/{own}") for boxes in (without, having)]
    expect(f"{what}: what the lines and the rest made is as much", count[0] == count[1] > 0, count)


def steady(what, boxes, later):
    moved = [id for id in boxes if id.startswith("line/") and boxes[id]["at"] != later.get(id, {}).get("at")]
    expect(f"{what}: a line's box moved", not moved, moved)


def opens(what, boxes, id, count, says, types=1):
    """a line's box opens as its type's does: on its objects, a hundred a page, each type from a page of its own on"""
    tabs = {t.split(T)[0]: t.split(T)[1] for t in boxes.get(id, {"tabs": ""})["tabs"].split(NL) if T in t}
    expect(f"{what}: its tabs", all((count + 99) // 100 <= int(tabs.get(t, 0)) < (count + 99) // 100 + types for t in ("bytes", "values")), [count, tabs])
    for tab in ("bytes", "values"):
        expect(f"{what}: its page of {tab}", re.search(says, opened.get((id, tab), "")), opened.get((id, tab)))


source = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "toys", "hs", "Types.hs")).read().split(NL)
at = lambda text: next(i + 1 for i, l in enumerate(source) if text in l)

bare, _, bare_pages = seen(plain, until="x53,700  ")
table, table_later, pages = seen(mapped, until=f"putOff, Types.hs:{at('putOff n = ')}  x5,000  ")
compare("Haskell", bare, table, "Main")
steady("Haskell", table, table_later)
rest = bare.get("made/own/Main/?", {"label": ""})
expect("Haskell: which types, and which switches tell the lines", "Node x40,000" in rest["label"] and "-finfo-table-map" in rest["label"]
       and "-fdistinct-constructor-tables" in rest["label"], rest)
named = {b["name"].split("  ")[0]: id for id, b in table.items() if b["in"] == "made/own/Main"}
for name in (f"putOff, Types.hs:{at('putOff n = ')}",):
    expect(f"Haskell: the line {name}", name in named, named)
nodes = next((id for name, id in named.items() if name.startswith("grown")), None)
expect("Haskell: the line that made the Nodes", nodes and number(table[nodes]["name"]) == 40000 and "made" in table[nodes]["tabs"], named)
expect("Haskell: its page says what it made, and shows the source",
       nodes and re.search(r"Main\.Node +40,000", pages[nodes]) and "source" in pages[nodes], pages.get(nodes))
opens("Haskell: the line that made the Nodes", table, nodes, 40000, r"Main\.Node\n1 to 100 of 40,000")
opens("Haskell: where no line is known", bare, "made/own/Main/?", number(bare["made/own/Main/?"]["name"]), r"1 to 100 of [\d,]+,", types=20) if "made/own/Main/?" in bare else expect("Haskell: a box without lines", False)
sites = [id for id in bare if id.startswith("site-")]
expect("Haskell: C's own by call site, with its chunks", "site-stgMallocBytes" in sites and all(bare[id]["in"] == "csites" for id in sites)
       and "stgMallocBytes" in bare_pages.get("site-stgMallocBytes", ""), sites)
expect("Haskell: nothing of it is 'not seen being allocated'", "site-(found)" not in bare, sites)

if python:
    shop = os.path.join(folder, "shop.py")
    with open(shop, "w") as f:
        f.write("import time\nclass Order:\n    def __init__(self, n):\n        self.number = n\n\ndef load(n):\n"
                "    return [Order(i) for i in range(n)]\n\norders = load(3000)\ntime.sleep(60)\n")
    bare, _, _ = seen(python, shop, until="Order", PYTHONTRACEMALLOC="0")
    traced, later, pages = seen(python, shop, until="load, shop.py:7  x3,000  ", PYTHONTRACEMALLOC="5")
    if "made/own/__main__" in bare: # (one that is read by type)
        compare("Python", bare, traced, "__main__")
        steady("Python", traced, later)
        expect("Python: what tells the lines", "tracemalloc" in bare["made/own/__main__/?"]["label"], bare["made/own/__main__/?"])
        load = next((id for id, b in traced.items() if b["name"].startswith("load, shop.py:7  x3,000")), None)
        expect("Python: the line that made them", load and "Order" in pages[load] and "[Order(i)" in pages[load], pages.get(load))
        opens("Python: the line that made them", traced, load, 3000, r"Order\n1 to 100 of 3,000")
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
