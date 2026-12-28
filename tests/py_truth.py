#!/usr/bin/env python3
"""py_truth.py HEAPPOPOTAMUS PYTHON PLUGIN: a Python heap by type, held against what Python says of itself (its
collector's objects and what they refer to). PLUGIN: tests/python_rt.c, built. With a script as a fourth argument that
program is measured, and the greatest differences are printed. Prints what is wrong; exits 1 if anything is."""
import os, re, shutil, subprocess, sys, tempfile, time

KINDS = r'''
import array, collections, struct, weakref

class Node:
    def __init__(self, i):
        self.label = "node %d" % i
        self.next = None
class Late:  # its attributes are set in another order than its class met them
    def __init__(self, i):
        if i % 2: self.a = "a%d" % i; self.b = i + 5000
        else: self.b = i + 5000; self.a = "a%d" % i
class Slots:
    __slots__ = ("left", "right")
class More(Slots):
    __slots__ = ("third",)
class Named(collections.namedtuple("Pair", "one two")): pass
class Kept(dict): pass
class Listed(list): pass
class Number(int): pass
class Dicted:
    def __init__(self, i): self.__dict__["key %d" % i] = "only %d" % i
class Watched: pass
class Text(str): pass
class Wrong(ValueError): pass
class Raw(bytes): pass
class Sized:
    def __init__(self):
        self.a = 100000000000000000063; self.b = -(2**64); self.c = 7**400; self.d = 2**30; self.e = 10**27; self.f = 1 << 40000; self.g = -5000
class Long:
    def __init__(self):
        self.text = 'line %d\n' * 1 % 7 + 'x' * 1000 + '\u00e9\n\u20ac\U0001f600'
        self.short = 'short'
        self.data = b'some bytes \xc3\xa9' * 20
        self.raw = bytearray(b'\x00\xff\x01' * 50)
        self.items = [i + 5000 for i in range(400)]
        self.names = {'k%d' % i: 'v%d' % i for i in range(3)}
        self.queue = collections.deque('q%d' % i for i in range(100))
        self.pair = ('one', 2222)
class Small:  # what lies in the interpreter's file, and not in the heap
    def __init__(self):
        self.numbers = {1, 2, 3}
        self.mixed = {None, False, 7, "a", "", b"", (), 3000}
        self.taken = {5, 6, 7}; self.taken.discard(6)
        self.none = {8}; self.none.clear()
        self.frozen = frozenset([4, 9])
        self.keys = {1: 2, None: True, "a": "", (): 256}
        self.items = [1, None, "b", ()]
        self.pair = (True, 0)

keep = []
long = [Long()]
small = [Small()]
raws = [Raw(b'raw-%d' % i) for i in range(9)]
sized = [Sized()]
texts = [Text('text %d' % i) for i in range(20)]
for t in texts: t.more = 'more'
errors = [Wrong('bad %d' % i, i + 5000) for i in range(20)]
nodes = [Node(i) for i in range(500)]
for a, b in zip(nodes, nodes[1:]): a.next = b
late = [Late(i) for i in range(300)]
slots = []
for i in range(200):
    m = More(); m.left = "left %d" % i; m.third = nodes[i]; slots.append(m)
named = [Named("one %d" % i, i + 7000) for i in range(150)]
kept = [Kept({"k%d" % i: "v%d" % i, i + 9000: nodes[i]}) for i in range(100)]
listed = [Listed(["l%d" % i] * 3) for i in range(90)]
numbers = [Number(i + 10**12) for i in range(80)]
dicted = [Dicted(i) for i in range(70)]
queue = collections.deque("q%d" % i for i in range(1000))
for i in range(130): queue.popleft()
several = {"s%d" % i for i in range(400)}
def count(n):
    mine = "mine %d" % n
    while True: yield mine
running = [count(i) for i in range(60)]
for g in running: next(g)
# weak references hold nothing, and letters that read as the address of an object refer to nothing
watched = [Watched() for i in range(40)]
watchers = [weakref.ref(w) for w in watched]
words = b"".join(struct.pack("<Q", id(n)) for n in nodes[:8])
false = [bytes(bytearray(words + b"%d" % i)) for i in range(110)]
letters = [(words + b"%d" % i).decode("latin-1") for i in range(110)]
# an instance with a weak reference to it and a dict of its own: both lie before it (3.12), and where the heap is low in the
# memory (a Python that isn't position independent: Ubuntu's) the first looks like a count, the other leads to an object
class Both: pass
both = [Both() for i in range(60)]
for i, o in enumerate(both): vars(o)["k%d" % i] = i + 6000
to_both = [weakref.ref(o) for o in both]
raw = array.array("Q", [id(n) for n in nodes])
'''

TRUTH = r'''
import gc, os, sys, time
def measure(path):
    def key(t):
        m = t.__dict__.get("__module__") if t.__flags__ & 512 else None
        return "%s.%s" % (m if isinstance(m, str) else t.__module__, t.__name__)
    gc.collect(); gc.disable()
    seen, order, todo = {}, [], list(gc.get_objects())
    mine = {id(seen), id(order), id(todo)}
    while todo:
        o = todo.pop()
        if id(o) in seen or id(o) in mine: continue
        seen[id(o)] = o; order.append(o); todo.extend(gc.get_referents(o))
    T, L = {}, {}
    for o in order:
        k = key(type(o)); c = T.setdefault(k, [0, 0]); c[0] += 1
        try: c[1] += sys.getsizeof(o)
        except Exception: pass
        rs = gc.get_referents(o)
        if isinstance(o, dict):  # (of one whose keys are all str it leaves the keys out)
            rs = [x for kv in dict.items(o) for x in kv]
        for r in rs:
            if r is not type(o): e = k, key(type(r)); L[e] = L.get(e, 0) + 1
    with open(path + ".part", "w") as f:
        for k, (n, b) in T.items(): f.write("T\t%s\t%d\t%d\n" % (k, n, b))
        for (a, b), n in L.items(): f.write("L\t%s\t%s\t%d\n" % (a, b, n))
source = open(sys.argv[1]).read().split('print("ready"')[0]
sys.argv = sys.argv[1:]
sys.path.insert(0, os.path.dirname(os.path.abspath(sys.argv[0])))
exec(compile(source, sys.argv[0], "exec"), globals())
measure(os.environ["TRUTH"])
gc.collect()
os.rename(os.environ["TRUTH"] + ".part", os.environ["TRUTH"])
time.sleep(3600)
'''

hp, python, plugin = sys.argv[1:4]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
os.makedirs(state + "/runtimes")
shutil.copy(plugin, state + "/runtimes/python.so")
open(state + "/truth.py", "w").write(TRUTH)
open(state + "/kinds.py", "w").write(KINDS)
script = os.path.abspath(sys.argv[4]) if len(sys.argv) > 4 else state + "/kinds.py"
wrong = []


def expect(what, ok, got=""):
    if not ok:
        wrong.append(f"{what}: {str(got)[:400]!r}")


def read(path):
    said = {"T": {}, "L": {}, "V": [], "H": [], "W": [], "B": []}
    for line in open(path, errors="replace"):
        f = line.rstrip(NL).split(T)
        if f[0] == "T":
            said["T"][f[1]] = [int(x) for x in f[2:]]
        elif f[0] == "L":
            said["L"][f[1], f[2]] = int(f[3])
        elif f[0] in said:
            said[f[0]].append(f[1:])
    return said


def measured(**env):
    truth, told = state + "/truth", state + "/told"
    for p in (truth, told):
        if os.path.exists(p):
            os.remove(p)
    asks = "__main__.Node next\n__main__.Late a\n__main__.More third\n__main__.Named one\n__main__.Kept 'k0'\n__main__.Dicted key 0\n__main__.Long text\n__main__.Small pair\n__main__.Number value\n__main__.Text value\n__main__.Wrong args\n__main__.Raw value\n__main__.Sized a"
    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=state, HEAPPOPOTAMUS_RUNTIMES=state + "/runtimes", TRUTH=truth, PY_TOLD=told,
                                  PY_ASK="" if len(sys.argv) > 4 else asks.replace("'", '"'), PYTHONDONTWRITEBYTECODE="1", **env))

    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        return p.stdout.read(int(p.stdout.readline().split(b"\t")[1])).decode(errors="replace")

    look = lambda: ask("refresh", NL + T.join(["0", "0", "30000", "30000", "2", "", "150"]))

    def until(there):  # (the types are asked for again only when ten times as long has passed as they took: a while, if it is slow)
        end = time.time() + 300
        while time.time() < end and not there():
            time.sleep(0.25)
            look()
            ask("index-delta", "0")
        return there()

    opened = ask("open", T.join([python, "", state + "/truth.py", script]))
    there = until(lambda: os.path.exists(truth))
    time.sleep(1.5)
    os.path.exists(told) and os.remove(told)
    began = time.time()
    if not there or not until(lambda: os.path.exists(told)):
        names = [l.split(T)[7] for l in ask("index").split(NL) if l.startswith("n" + T)]
        p.kill()
        print(f"{env}: {'the types were not told' if there else 'the program did not say its own numbers'} within 300 s; at open: {opened[:200]!r}; the map: {names[:12]}", end="")
        sys.exit(1)
    took = time.time() - began
    p.stdin.write(b"quit\t0\n")
    p.stdin.close()
    p.wait(10)
    return read(truth), read(told), took


# what is no reference to the collector, and is one: what code, a class and the members of C types name
UNSEEN = {"builtins.code", "builtins.type", "abc.ABCMeta", "builtins.frame", "builtins.member_descriptor", "builtins.method_descriptor",
          "builtins.getset_descriptor", "builtins.classmethod_descriptor", "collections.abc._DeprecateByteStringMeta"}
if len(sys.argv) > 4:
    true, said, took = measured()
    count = lambda t: sum(v[0] for k, v in t.items() if k != "no object")
    print(f"a look {took:.2f} s; types {len(true['T'])}, said {len(said['T'])}; objects {count(true['T'])}, said {count(said['T'])}")
    print("  memory that is no object:", said["T"].get("no object"))
    far = sorted(set(true["T"]) | set(said["T"]), key=lambda k: -abs(true["T"].get(k, [0])[0] - said["T"].get(k, [0])[0]))
    for k in far[:15]:
        print(f"  {k}: {true['T'].get(k)}, said {said['T'].get(k)}")
    more = sorted((k for k in said["L"] if k not in true["L"] and k[0] not in UNSEEN), key=lambda k: -said["L"][k])
    print(f"  links {len(true['L'])}, said {len(said['L'])}; said and not there: {[(k, said['L'][k]) for k in more[:15]]}")
    shutil.rmtree(state, ignore_errors=True)
    sys.exit()

# (with the allocator's checks each block has its size and a sign before it; developer mode puts them on)
for how in [{}, {"PYTHONMALLOC": "malloc"}, {"PYTHONMALLOC": "debug"}, {"PYTHONMALLOC": "malloc_debug"}, {"PYTHONDEVMODE": "1"}]:
    true, said, _ = measured(**how)
    for key in ["Node", "Late", "More", "Named", "Kept", "Listed", "Number", "Dicted", "Watched", "Both"]:
        key = "__main__." + key
        want, got = true["T"][key][0], said["T"].get(key, [0])[0]
        expect(f"{how} {key}", want == got, [want, got])
        for (a, b), n in true["L"].items():
            # (what is in the interpreter's own file isn't read: a small number, None, a letter)
            if a == key and b in ("builtins.str", "__main__.Node") or (a, b) == ("__main__.Late", "builtins.int"):
                expect(f"{how} {a} -> {b}", said["L"].get((a, b)) == n, [n, said["L"].get((a, b))])
    for a, b, n in [("collections.deque", "builtins.str", 970), ("builtins.generator", "builtins.str", 60)]:
        expect(f"{how} {a} -> {b}", said["L"].get((a, b)) == n <= true["L"].get((a, b), 0), [said["L"].get((a, b)), true["L"].get((a, b)), n])
    # (attributes set by way of __dict__ may lie in the instance all the same: 3.13 on)
    more = {k: n for k, n in said["L"].items() if k not in true["L"] and k[0] not in UNSEEN and k[0] != "builtins.tuple" and k not in {("__main__.Dicted", "builtins.str"), ("__main__.Both", "builtins.int")}}
    expect(f"{how}: no reference that isn't there", not [k for k in more if "__main__" in k[0] + k[1] or k[0] in ("builtins.str", "builtins.bytes", "array.array")], more)
    expect(f"{how}: a weak one is none", ("weakref.ReferenceType", "__main__.Watched") not in said["L"])
    expect(f"{how}: each found again where it was", not said["W"], said["W"])
    rows = lambda key: [v[3:] for v in said["V"] if v[0] == "__main__." + key]
    expect(f"{how}: a row by its attributes", len(rows("Node")) == 100 and all(re.fullmatch(r'label="node \d+" next=(None)?', " ".join(r[1:])) for r in rows("Node")), rows("Node")[:3])
    expect(f"{how}: set in either order, the names are right", len(rows("Late")) == 100 and all(re.fullmatch(r'a="a\d+"', next((f for f in r if f.startswith("a=")), "")) and any(re.fullmatch(r"b=\d+", f) for f in r) for r in rows("Late")), rows("Late")[:3])
    expect(f"{how}: slots, those of the class above, too", all([f.split("=")[0] for f in r[1:]] == ["left", "third"] for r in rows("More")) and rows("More"), rows("More")[:3])
    expect(f"{how}: a dict's keys", any(f.startswith('"k') for r in rows("Kept") for f in r), rows("Kept")[:3])
    expect(f"{how}: attributes in a dict", any(re.fullmatch(r'key \d+="only \d+"', f) for r in rows("Dicted") for f in r), rows("Dicted")[:3])
    whole = {b[1]: (int(b[2]), int(b[3]), bytes.fromhex(b[4]).decode()) for b in said["B"] if b[0] == "__main__.Long"}
    small = {b[1]: bytes.fromhex(b[4]).decode() for b in said["B"] if b[0] == "__main__.Small"}
    items = lambda key: sorted(small.get(key, "")[1:-1].split(", "))
    expect(f"{how}: a set of what lies in the interpreter's file", items("numbers") == ["1", "2", "3"] and items("mixed") == sorted(["None", "False", "7", '"a"', '""', 'b""', "tuple", "0 items", "3000"]) and items("frozen") == ["4", "9"], small)
    expect(f"{how}: a set without what was taken out", items("taken") == ["5", "7"] and small.get("none") == "{}", small)
    expect(f"{how}: a dict, a list, a tuple of such", small.get("keys", "").startswith('{1: 2, None: True, "a": "", ') and small.get("items", "").startswith('[1, None, "b", ') and small.get("pair") == "(True, 0)", small)
    text = "line 7\n" + "x" * 1000 + "\u00e9\n\u20ac\U0001f600"
    expect(f"{how}: a long text whole, with its line ends", whole.get("text") == (len(text), len(text), text), whole.get("text"))
    expect(f"{how}: a short one is all of it", whole.get("short") == (0, 5, "short"), whole.get("short"))
    expect(f"{how}: bytes that are text, and those that are none", whole.get("data") == (260, 260, "some bytes \u00e9" * 20) and whole.get("raw") == (150, 150, ""), [whole.get("data"), whole.get("raw")])
    expect(f"{how}: a list's first items", whole.get("items", (0, 0, ""))[1] == 400 and whole["items"][2].startswith("[5000, 5001, ") and whole["items"][2].endswith(", 5299, ...]"), whole.get("items"))
    expect(f"{how}: a dict, a tuple, a deque", all(whole.get(k, (0, 0, ""))[2].startswith(v) for k, v in [("names", '{"k0": "v0", "k1": "v1", '), ("pair", '("one", 2222)'), ("queue", '["q0", "q1", "q2", ')]), [whole.get(k) for k in ("names", "pair", "queue")])
    expect(f"{how}: a namedtuple by its names", len(rows("Named")) == 100 and all(re.fullmatch(r'one="one \d+" two=\d+', " ".join(r[1:])) for r in rows("Named")), rows("Named")[:3])
    expect(f"{how}: a number's class, its value", rows("Number") and all(re.fullmatch(r"value=10000000000\d\d", " ".join(r[1:])) for r in rows("Number")), rows("Number")[:3])
    expect(f"{how}: a text's class, and what else it has", len(rows("Text")) == 20 and all(re.fullmatch(r'value="text \d+" more="more"', " ".join(r[1:])) for r in rows("Text")), rows("Text")[:3])
    expect(f"{how}: an exception, what it was made with", len(rows("Wrong")) == 20 and all(r[1].startswith("args=") for r in rows("Wrong")), rows("Wrong")[:3])
    expect(f"{how}: bytes' class in quotes", len(rows("Raw")) == 9 and all(re.fullmatch(r'value=b"raw-\d"', " ".join(r[1:])) for r in rows("Raw")), rows("Raw")[:3])
    big = str(7**400)
    expect(f"{how}: big numbers", rows("Sized") and rows("Sized")[0][1:] == ["a=100000000000000000063", f"b=-{2**64}", f"c={big[:20]}... ({len(big)} digits)", f"d={2**30}", f"e={10**27}", "f=a number of more than 11997 digits", "g=-5000"], rows("Sized"))
    held = {tuple(h) for h in said["H"]}
    expect(f"{how}: who holds it, by its field", {("__main__.Node", "next", "it"), ("__main__.More", "third", "it"), ("__main__.Late", "a", "it"), ("__main__.Named", "one", "it")} <= held, held)
shutil.rmtree(state, ignore_errors=True)
print("; ".join(wrong)[:4000], end="")
sys.exit(1 if wrong else 0)
