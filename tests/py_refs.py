#!/usr/bin/env python3
"""py_refs.py HEAPPOPOTAMUS PYTHON: by address and by call site, which of a Python program's chunks point to which: only what its
objects refer to, and no letters, hashes or leftovers that read like an address (PYTHONMALLOC=malloc: each object a chunk).
Prints what is wrong; exits 1 if anything is."""
import os, shutil, subprocess, sys, tempfile

PROGRAM = r'''
import collections, contextvars, gc, os, struct, sys, time, weakref
class Node:
    def __init__(self, i): self.label = "node %d" % i; self.next = None
class Slots: __slots__ = ("a", "b")
nodes = [Node(i) for i in range(300)]
for a, b in zip(nodes, nodes[1:]): a.next = b
table = {"key %d" % i: nodes[i] for i in range(200)}
mixed = {i + 5000: "value %d" % i for i in range(100)}
some = {"in a set %d" % i for i in range(5)}
pairs = [("one %d" % i, nodes[i]) for i in range(100)]
words = b"".join(struct.pack("<Q", id(n)) for n in nodes[:12])
texts = [(words + b"%d" % i).decode("latin-1") for i in range(60)]
raw = [words + b"%d" % i for i in range(60)]
long = (words * 3000).decode("latin-1")
slots = []
for i in range(50):
    s = Slots(); s.a = nodes[i]; s.b = "slot %d" % i; slots.append(s)
watched = [weakref.ref(n) for n in nodes[:30]]
gone = [("left behind %d" % i, nodes[i]) for i in range(300)]; del gone
fresh = [str(i) * 3 for i in range(1000, 1600)]
queue = collections.deque(nodes[:100])
names = [contextvars.ContextVar("name %d" % i) for i in range(12)]
def context(k):
    for i, v in enumerate(names): v.set(nodes[k + i])
contexts = [contextvars.Context() for k in range(20)]
for k, c in enumerate(contexts): c.run(context, k)
gc.collect(); gc.disable()
seen, order, todo = {}, [], [nodes, table, mixed, some, pairs, texts, raw, long, slots, watched, fresh, queue, contexts]
while todo:
    o = todo.pop()
    if id(o) in seen or isinstance(o, (type, type(sys), type(PROGRAM_FUNCTION := (lambda: 0)))): continue
    seen[id(o)] = o; order.append(o)
    todo.extend(gc.get_referents(o))
    if isinstance(o, dict): todo.extend(o)
with open(os.environ["TRUTH"] + ".part", "w") as f:
    for o in order:
        rs = gc.get_referents(o) + (list(o) if isinstance(o, dict) else [])
        f.write("%x %s %s\n" % (id(o), type(o).__name__, " ".join("%x" % id(r) for r in rs)))
os.rename(os.environ["TRUTH"] + ".part", os.environ["TRUTH"])
time.sleep(600)
'''
hp, python = sys.argv[1:3]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
open(state + "/refs.py", "w").write(PROGRAM)
truth = state + "/truth"
wrong = []


def expect(what, ok, got=""):
    if not ok:
        wrong.append(f"{what}: {str(got)[:400]!r}")


out = subprocess.run([hp, "index", "--after", "4000", python, state + "/refs.py"], capture_output=True,
                     env=dict(os.environ, XDG_STATE_HOME=state, PYTHONMALLOC="malloc", TRUTH=truth)).stdout.decode(errors="replace")
objects = {}
for line in open(truth):
    f = line.split()
    objects[int(f[0], 16)] = f[1], {int(x, 16) for x in f[2:]}


def object_at(chunk):  # after the collector's header, or that and the place of its dict
    return next((chunk + off for off in (0, 16, 32) if chunk + off in objects), 0)


said, tables = {}, {}  # (tables: what is no object, and what it points to)
for line in out.split(NL):
    f = line.split(T)
    if f[0] == "e" and f[1] == "use" and f[2].startswith("0x") and f[3].startswith("0x"):
        a, b = int(f[2], 16), int(f[3], 16)
        if object_at(a):
            said.setdefault(object_at(a), set()).add(object_at(b) or -b)
        else:
            tables.setdefault(a, set()).add(object_at(b))
false, count = {}, {}
for a, to in said.items():
    kind, refs = objects[a]
    for b in (b for b in to if b > 0):
        count[kind] = count.get(kind, 0) + 1
        if b not in refs and kind != "ContextVar":  # (it keeps the value it had last, and gc isn't told)
            false.setdefault(kind, []).append((hex(a), hex(b), objects[b][0]))
expect("no line that isn't a reference", not false, {k: (len(v), v[:2]) for k, v in false.items()})
expect("letters and bytes point to nothing", not count.get("str") and not count.get("bytes"), count)
OWN = "Node", "tuple", "Slots", "hamt_bitmap_node"
# and those that are references are there: an object's own, or in a table it points to (before 3.13 an instance's values)
found = {a: {b for b in to if b > 0} | {c for b in to if b < 0 for c in tables.get(-b, ())} for a, to in said.items()}
lost = [(hex(a), kind) for a, (kind, refs) in objects.items() if kind in OWN
        for r in refs if r in objects and objects[r][0] in ("Node", "str") and r not in found.get(a, ())]
total = sum(1 for kind, refs in objects.values() if kind in OWN for r in refs if r in objects and objects[r][0] in ("Node", "str"))
expect("each reference of an object's own is there", total > 800 and len(lost) <= total // 50, [len(lost), total, lost[:5]])
held = [r in found.get(a, ()) for a, (kind, refs) in objects.items() if kind == "hamt_bitmap_node" for r in refs if r in objects]
expect("what a context's variables are is there", len(held) > 200 and all(held), [len(held), held.count(False)])
shutil.rmtree(state, ignore_errors=True)
print("; ".join(wrong)[:4000], end="")
sys.exit(1 if wrong else 0)
