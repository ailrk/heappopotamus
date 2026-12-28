#!/usr/bin/env python3
"""py_made.py HEAPPOPOTAMUS PYTHON PLUGIN: which lines of a Python program make its objects, with tracemalloc on and off.
PLUGIN: tests/python_rt.c, built. Prints what is wrong; exits 1 if anything is."""
import os, shutil, subprocess, sys, tempfile, time

SHOP = '''import json
class Order:
    def __init__(self, n):
        self.n = n
        self.text = "order %d" % n
class Line:
    def __init__(self, k): self.k = k
    @classmethod
    def new(cls, k): return cls(k)
def load(n):
    return [Order(i)
            for i in range(n)]
def one():
    return Order(-1)
def lines(n):
    a = [Line(i) for i in range(n)]
    b = [Line.new(i) for i in range(7)]
    return a + b
def check(x): return isinstance(x, Order) or Order is None
class Store:
    def fill(self, n):
        for i in range(3): json.dumps([i])
        self.got = [Order(i) for i in range(n)]
'''
MAIN = '''import time
import shop
from shop import Line as L, Order
a = shop.load(300)
b = [shop.one() for i in range(20)]
c = shop.lines(50)
s = shop.Store(); s.fill(40)
d = [L(i) for i in range(30)]
e = [shop.Order(i) for i in range(5)]
f = [Order(i) for i in range(3)]
for i in range(2000): shop.check(i); shop.one()  # (the interpreter rewrites what runs often)
while True: time.sleep(1)
'''
ORDERS = {("shop", "load", "shop.py", 11): 300, ("shop", "Store.fill", "shop.py", 23): 40, ("shop", "one", "shop.py", 14): 20,
          ("__main__", "<module>", "main.py", 9): 5, ("__main__", "<module>", "main.py", 10): 3}
LINES = {("shop", "lines", "shop.py", 16): 50, ("__main__", "<module>", "main.py", 8): 30, ("shop", "Line.new", "shop.py", 9): 7}

hp, python, plugin = sys.argv[1:4]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
os.makedirs(state + "/runtimes")
shutil.copy(plugin, state + "/runtimes/python.so")
open(state + "/shop.py", "w").write(SHOP)
open(state + "/main.py", "w").write(MAIN)
wrong = []


def expect(what, ok, got=""):
    if not ok:
        wrong.append(f"{what}: {str(got)[:400]!r}")


def asked(**env):
    told = state + "/told"
    if os.path.exists(told):
        os.remove(told)
    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=state, HEAPPOPOTAMUS_RUNTIMES=state + "/runtimes", PY_TOLD=told,
                                  PY_PLACES="shop.Order\nshop.Line\nbuiltins.str", PYTHONDONTWRITEBYTECODE="1", **env))

    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        return p.stdout.read(int(p.stdout.readline().split(b"\t")[1]))

    ask("open", T.join([python, "", state + "/main.py"]))
    places, said, made, told_wrong, seen = {}, {}, {}, [], []
    until = time.time() + 300  # (asked for again only when ten times as long has passed as it took)
    while time.time() < until:
        time.sleep(0.5)
        ask("refresh", NL + T.join(["0", "0", "30000", "30000", "2", "", "150"]))
        if not os.path.exists(told):
            continue
        places, said, made, told_wrong, seen = {}, {}, {}, [], []
        for line in open(told, errors="replace"):
            f = line.rstrip(NL).split(T)
            if f[0] == "S":
                said[f[1]] = f[3]
            elif f[0] == "P":
                places.setdefault(f[1], {})[f[2], f[3], os.path.basename(f[4]), int(f[5])] = int(f[7])
            elif f[0] == "M":
                made.setdefault(f[1], []).append(f[2] if len(f) > 2 else "")
            elif f[0] == "X":
                told_wrong.append(f[1])
            elif f[0] == "K":  # types, lines with a count, objects, what was followed
                seen = [int(n) for n in f[1:]]
        if seen and ("__main__", "<module>", "main.py", 10) in places.get("shop.Order", {}):
            break
    p.stdin.write(b"quit\t0\n")
    p.stdin.close()
    p.wait(10)
    expect("what each line made, object by object", not told_wrong, told_wrong)
    expect("there was something to compare", seen and seen[0] > 10 and seen[2] > 1000 and seen[3] > 3, seen)
    expect("lines", bool(seen and seen[1] > 10) == ("PYTHONTRACEMALLOC" in env), seen)
    return places, said, made


# without it: the lines that call the class by any of its names, not those that only name it, and no count
places, said, made = asked()
expect("the lines that call Order", places.get("shop.Order") == {k: 0 for k in ORDERS}, places.get("shop.Order"))
expect("the lines that call Line, not cls()", places.get("shop.Line") == {k: 0 for k in LINES if k[1] != "Line.new"}, places.get("shop.Line"))
expect("what it takes to know more is said", all("tracemalloc" in s for s in said.values()) and len(said) == 3, said)
expect("an object says nothing it doesn't know", set(made["shop.Order"]) == {""}, made)
expect("of a str nothing is made up", not places.get("builtins.str"), places.get("builtins.str"))
# with it: each object's
places, said, made = asked(PYTHONTRACEMALLOC="10")
expect("traced: Order", places.get("shop.Order") == ORDERS, places.get("shop.Order"))
expect("traced: Line, by the nearest of the program's own lines", places.get("shop.Line") == LINES, places.get("shop.Line"))
expect("traced: each object its line", all(m.split(":")[0] in ("load, shop.py", "one, shop.py", "Store.fill, shop.py", "<module>, main.py") for m in made["shop.Order"]), made)
expect("traced: strings, too", places["builtins.str"].get(("shop", "Order.__init__", "shop.py", 5)) == 368, places["builtins.str"])
places, said, made = asked(PYTHONTRACEMALLOC="10", PYTHONMALLOC="debug")
expect("traced, with the allocator's checks on: Order", places.get("shop.Order") == ORDERS, places.get("shop.Order"))
shutil.rmtree(state, ignore_errors=True)
print("; ".join(wrong)[:4000], end="")
sys.exit(1 if wrong else 0)
