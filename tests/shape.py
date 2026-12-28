#!/usr/bin/env python3
"""shape.py HEAPPOPOTAMUS TOY-SHAPE: the grain `shape` on a program whose structures are known
(toys/shape.c). From its world: every chunk the world reaches and no other, each site's chunks named
for what they make. From the tree's root: the tree alone. With no chunk selected: nothing, and why.
Prints what is wrong; exits 1 if anything is."""
import os, re, subprocess, sys, tempfile, time

hp, toy = sys.argv[1], sys.argv[2]
T, NL = "\t", "\n"
wrong = []
shown = {}  # the world's sites as named, for SHAPE_SHOW=1
state = tempfile.mkdtemp()
env = dict(os.environ, XDG_STATE_HOME=state)
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env)

def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip(NL)
    return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

def view(sel):
    return T.join(["0", "0", "30000", "30000", "0.05", sel, "150"])

last_index = []
links = []  # the shape's links in the index names() read last: (from, to, both nodes of it)

KINDS = ("to the same page", "to another page")  # a link, by how far its pointer leads


def names():
    """the root's name, and each site's by its function"""
    ask("refresh", NL + view(""))
    root, sites = "", {}
    index = ask("index-delta", "0").split(NL)
    last_index[:] = index
    ids = {line.split(T)[1] for line in index if line.startswith("n" + T)}
    links[:] = [(f[2], f[3], f[2] in ids and f[3] in ids) for f in (line.split(T) for line in index) if f[0] == "e" and f[1] in KINDS]
    for line in index:
        f = line.split(T)
        if len(f) > 3 and f[0] == "n" and f[1] == ".":
            root = next(x for x in f[2:] if " chunk" in x)
        elif len(f) > 3 and f[0] == "n" and f[1].startswith("site-") and "/" not in f[1]:
            sites[f[1][5:]] = next((x for x in f[2:] if " chunk" in x), "")
    return root, sites

ask("hello", "3")
ask("open", T.join([toy, "site"]))
where = {}
log = os.path.join(state, "heappopotamus", os.path.basename(toy) + ".log")
for _ in range(100):
    time.sleep(0.1)
    m = re.search(r"world (\S+) items (\S+) tree (\S+) ring (\S+) table (\S+) last (\S+) leaf (\S+) mid (\S+) up (\S+)", open(log).read() if os.path.exists(log) else "")
    if m:
        where = dict(zip(["world", "items", "tree", "ring", "table", "last", "leaf", "mid", "up"], m.groups()))
        break
if not where:
    print("the toy never said where its world is", end="")
    sys.exit(1)
time.sleep(0.3)
ask("refresh", NL + view(""))

def expect(what, sites, site, count, *says):
    name = sites.get(site, "")
    if not re.search(rf"\b{count} chunks?\b", name):
        wrong.append(f"{what}: {site} is '{name}', not {count} chunks")
    for s in says:
        if s not in name:
            wrong.append(f"{what}: {site} is '{name}', without '{s}'")

if any("all-links" in line for line in ask("index-delta", "0").split(NL)):
    wrong.append("by site: the window is asked to draw all links")

# nothing selected: every structure there is (never an empty map to stare at)
ask("grain", "shape")
root, sites = names()
if "every structure" not in root:
    wrong.append(f"nothing selected: '{root}' with {len(sites)} sites")
for site, count in {"leaf_new": 1023, "item_new": 5000, "both_new": 100, "main": 3000}.items():
    expect("nothing selected", sites, site, count)

# the world: all it holds, and nothing of the 3000 it does not reach
ask("grain", "site")
ask("refresh", NL + view(where["world"]))
ask("grain", "shape")
root, sites = names()
if not re.search(r"\b11325 chunks\b", root) or "reached from " + where["world"] not in root:
    wrong.append(f"the world: the map is '{root}'")
shown = dict(sites, **{".": root})
expect("the world", sites, "world_new", 1)
expect("the world", sites, "item_new", 5000, "a chain of 5000 by +0", "+8 -> name_new")
expect("the world", sites, "name_new", 5000)
expect("the world", sites, "leaf_new", 1023, "a tree of 1023 by +8, +16, 10 deep")
expect("the world", sites, "both_new", 100, "a chain of 100 by +0, back by +8")
expect("the world", sites, "table_new", 1, "200 words -> cell_new")
expect("the world", sites, "cell_new", 200)
if "main" in sites:
    wrong.append("the world: main's chunks are on the map, which it does not reach")

# the tree's root: the tree alone
ask("grain", "site")
ask("refresh", NL + view(where["tree"]))
ask("grain", "shape")
root, sites = names()
if list(sites) != ["leaf_new"] or not re.search(r"\b1023 chunks\b", root):
    wrong.append(f"the tree: '{root}' with sites {sorted(sites)}")

# where it begins is said: the root's bucket, from far
if not any(f[0] == "n" and "(root)" in line for line in last_index for f in [line.split(T)]):
    wrong.append("the tree: no node is said to be its root")

# its links are said for a window that draws them all: between nodes of the map, none to itself
if not any(("a" + T + "." + T + "all-links:" + kind + T + "1") in last_index for kind in KINDS):
    wrong.append("the tree: the window is not asked to draw all its links")
if not links or any(a == b or not known for a, b, known in links):
    wrong.append(f"the tree: its links as said are {links[:3]} ({len(links)})")

# any chunk of a structure gives the whole of it: a leaf the tree, the list's last node the list (and its
# names), the middle of the list linked both ways all of that; and never the world that holds them
for what, sel, want in [
    ("a leaf", "leaf", {"leaf_new": 1023}),
    ("the list's last", "last", {"item_new": 5000, "name_new": 5000}),
    ("the middle of the list both ways", "mid", {"both_new": 100}),
]:
    ask("grain", "site")
    ask("refresh", NL + view(where[sel]))
    ask("grain", "shape")
    root, sites = names()
    if sorted(sites) != sorted(want):
        wrong.append(f"{what}: its shape has the sites {sorted(sites)}")
    for site, count in want.items():
        expect(what, sites, site, count)

# a call site selected, not a chunk (its box, or a bucket of it): every structure it makes
for what, sel in [("a site", "site-leaf_new"), ("a site's bucket", None)]:
    ask("grain", "site")
    ask("refresh", NL + view(""))
    if sel is None:
        sel = next(f[1] for f in (l.split(T) for l in ask("index-delta", "0").split(NL)) if f[0] == "n" and f[1].startswith("site-item_new/"))
    ask("refresh", NL + view(sel))
    ask("grain", "shape")
    root, sites = names()
    want = {"leaf_new": 1023} if what == "a site" else {"item_new": 5000, "name_new": 5000}  # its chunks' list
    if sorted(sites) != sorted(want):
        wrong.append(f"{what} ({sel}): its shape has the sites {sorted(sites)}: '{root}'")
    for site, count in want.items():
        expect(what, sites, site, count)

# a bucket by address selected: the structures its chunks are in (here the tree, whose root it holds)
ask("grain", "address")
ask("refresh", NL + view(""))
at = int(where["tree"], 16)
sel = ""
for f in (l.split(T) for l in ask("index-delta", "0").split(NL)):
    m = re.fullmatch(r".*/([0-9a-f]+)\+([0-9a-f]+)", f[1]) if f[0] == "n" else None
    if m and int(m[1], 16) <= at < int(m[1], 16) + int(m[2], 16):
        sel = f[1]
ask("refresh", NL + view(sel))
ask("grain", "shape")
root, sites = names()
expect(f"a bucket by address ({sel})", sites, "leaf_new", 1023)

# what took a finer look: a tree whose nodes name their parent is a tree, drawn from its root; several
# structures made at one place are each counted; one stray word is no field
for site, says in [
    ("up_new", ["a tree of 1023 by +8, +16, 10 deep, back by +24"]),
    ("up_first_new", ["a tree of 127 by +8, +16, 7 deep, back by +0"]),
    ("loop_new", ["5 rings of 4 by +0"]),
    ("loop_too_new", ["a chain of 3 and a ring of 6 by +0"]),
    ("odd_new", ["a chain of 100 by +0"]),
]:
    ask("grain", "site")
    ask("refresh", NL + view("site-" + site))
    ask("grain", "shape")
    root, sites = names()
    expect("the site " + site, sites, site, sites.get(site, "? chunks").split(" chunk")[0].split()[-1], *says)
    if site == "odd_new" and "+16 -> leaf_new (1 of 100)" not in sites.get(site, ""):
        wrong.append(f"a stray word is not said to be one chunk's of a hundred: '{sites[site]}'")
    if site.startswith("up") and sum("(root)" in line and "/" in line.split(T)[1] for line in last_index if line.startswith("n" + T)) != 1:
        wrong.append(f"the site {site}: not one box is said to hold the root")

# from a leaf of the tree with parents: the same tree, from its root down (its depth is told from there)
ask("grain", "site")
ask("refresh", NL + view(where["up"]))
ask("grain", "shape")
root, sites = names()
expect("a leaf of the tree with parents", sites, "up_new", 1023, "a tree of 1023 by +8, +16, 10 deep, back by +24")
roots = [line.split(T)[1] for line in last_index if line.startswith("n" + T) and "(root)" in line and "/" in line.split(T)[1]]
if len(roots) != 1:
    wrong.append(f"a leaf of the tree with parents: {len(roots)} boxes are said to hold the root")
# drawn as a tree in tight pieces: the box with the root is over all the others and about their middle,
# no box is over another, and the whole is a block, not a line (the tree's top was as wide as its leaves)
boxes = {f[1]: [float(x) for x in f[2:6]] for f in (line.split(T) for line in last_index) if f[0] == "b" and f[1].startswith("site-up_new/")}
if roots and boxes:
    top = boxes[roots[0]]
    across = max(b[0] + b[2] for b in boxes.values()) - min(b[0] for b in boxes.values())
    down = max(b[1] + b[3] for b in boxes.values()) - min(b[1] for b in boxes.values())
    middle = top[0] + top[2] / 2 - min(b[0] for b in boxes.values())
    if any(b[1] < top[1] for b in boxes.values()) or not 0.25 * across < middle < 0.75 * across:
        wrong.append(f"a leaf of the tree with parents: the root's box {top} is not over the others, about their middle")
    if across > 4 * down or down > 4 * across:
        wrong.append(f"a leaf of the tree with parents: the tree is {across:.0f} by {down:.0f}, a line and no block")
    bs = sorted(boxes.values())
    over = sum(1 for i, a in enumerate(bs) for b in bs[i + 1:] if b[0] < a[0] + a[2] and a[1] < b[1] + b[3] and b[1] < a[1] + a[3])
    if over:
        wrong.append(f"a leaf of the tree with parents: {over} pairs of its {len(bs)} boxes are over one another")

# a region's box by address: all the structures in it; the program's box: all there are
for what, sel in [("a region", "heap"), ("the program", ".")]:
    ask("grain", "address")
    ask("refresh", NL + view(sel))
    ask("grain", "shape")
    root, sites = names()
    for site, count in {"leaf_new": 1023, "item_new": 5000, "both_new": 100, "main": 3000, "up_new": 1023}.items():
        expect(what, sites, site, count)

p.stdin.close()
p.wait(20)

# a list longer than a map takes (200,000 chunks), its last node selected: that node is on the map
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env)
ask("hello", "3")
ask("open", T.join([toy, "site", "150000"]))
far = head = ""
for _ in range(200):
    time.sleep(0.1)
    m = re.search(r"long first (\S+) last (\S+)", open(log).read() if os.path.exists(log) else "")
    if m:
        head, far = m[1], m[2]
        break
time.sleep(0.5)
ask("refresh", NL + view(far))
ask("grain", "shape")
ask("refresh", NL + T.join(["0", "0", "1e7", "1e7", "9", far, "150"]))
index = ask("index-delta", "0").split(NL)
root = next((x for line in index for x in line.split(T)[2:] if line.startswith("n" + T + "." + T) and "chunks" in x), "")
if not far or not any(line.startswith("n" + T + far + T) for line in index):
    wrong.append(f"a list past the limit: its last node {far}, selected, is not on the map: '{root}'")
if "left out" not in root:
    wrong.append(f"a list past the limit: it is not said that what leads to the node is left out: '{root}'")


# a long list costs by its length, not by its length squared: from its head, the look of this one (the
# first 100,000 of 150,000 nodes, and their names) took 6 s before the ways to a structure's first chunk
# were shortened as they were gone
ask("grain", "site")
ask("refresh", NL + view(head))
start = time.time()
ask("grain", "shape")
ask("refresh", NL + view(head))
if time.time() - start > 5:
    wrong.append(f"a list of 150,000: its shape took {time.time() - start:.1f} s")

# in and out of `shape` ten times more: what it took is given back each time (resident memory stays near
# what it was after the first time, when the map had come to keep its two builds of this heap)
def resident():
    return int(re.search(r"VmRSS:\s+(\d+)", open(f"/proc/{p.pid}/status").read())[1]) // 1024


def in_and_out():
    ask("grain", "site")
    ask("refresh", NL + view(far))
    ask("index-delta", "0")
    ask("grain", "shape")
    ask("refresh", NL + view(far))
    ask("index-delta", "0")


in_and_out()
ask("grain", "site")
ask("refresh", NL + view(""))
once = resident()
for _ in range(10):
    in_and_out()
ask("grain", "site")
ask("refresh", NL + view(""))
if resident() > once * 1.15 + 8:
    wrong.append(f"in and out of shape ten times: {resident()} MB resident, {once} MB after the first time")

# and what a heap of this size takes at all: 300,000 chunks, the map cut by address and by site again
# (so it has been built more than once). 82 MB as this was written, 240 MB before the map was made to
# keep of every chunk only what it needs; the limit has room for another kernel and allocator
ask("grain", "address")
ask("refresh", NL + view(""))
ask("index-delta", "0")
ask("grain", "site")
ask("refresh", NL + view(""))
ask("index-delta", "0")
# (98 MB now; built with the sanitizers, as `just test` does, 129 to 134 of the same: their shadow of it)
most = 170 if b"__asan_init" in open(hp, "rb").read() else 130
if resident() > most:
    wrong.append(f"a heap of 300,000 chunks: {resident()} MB resident, where 98 did (the limit is {most})")
p.stdin.close()
p.wait(20)
if os.environ.get("SHAPE_SHOW"):
    print(NL.join(f"{k}: {v}" for k, v in sorted(shown.items())))
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
