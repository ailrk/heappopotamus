#!/usr/bin/env python3
"""py_rows.py HEAPPOPOTAMUS PYTHON PLUGIN: the rows of a type's pages come to exactly the bytes the type is counted with, for
every type of a Python program that stands still. PLUGIN: tests/python_rt.c, built. Prints what is wrong; exits 1 if anything
is."""
import os, shutil, subprocess, sys, tempfile, time

PROGRAM = '''import time
from collections import deque
class Order:
    def __init__(self, n):
        self.number = n; self.name = "x"; self.price = 1.5; self.paid = True
class Slotted:
    __slots__ = ("a",)
    def __init__(self): self.a = 1
class Grown:
    pass
orders = [Order(i) for i in range(1700)]
slotted = [Slotted() for i in range(1000)]
grown = [Grown() for i in range(50)]
for g in grown:
    for i in range(40): setattr(g, "a%d" % i, i)  # (more than the instance has room for: a dict)
lists = [[i] * 5 for i in range(1000)]
dicts = [{i: str(i), "k": i} for i in range(300)]
sets = [set(range(i, i + 20)) for i in range(100)]
deques = [deque(range(200)) for i in range(20)]
big = [b"x" * 100000, list(range(50000)), "\\u20ac" * 9000]
buffers = [bytearray(300) for i in range(200)]
views = [memoryview(b) for b in buffers]  # (each leads to its bytearray's block, which is counted once)
while True: time.sleep(1000)
'''
hp, python, plugin = sys.argv[1:4]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
os.makedirs(state + "/runtimes")
shutil.copy(plugin, state + "/runtimes/python.so")
open(state + "/main.py", "w").write(PROGRAM)
wrong = []


def asked(**env):
    """per type (objects, bytes) as it is counted, and (objects, bytes, wrong ones) as its rows have it"""
    told = state + "/told"
    if os.path.exists(told):
        os.remove(told)
    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=state, HEAPPOPOTAMUS_RUNTIMES=state + "/runtimes", PY_TOLD=told,
                                  PY_ROWS="1", PYTHONDONTWRITEBYTECODE="1", **env))

    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        p.stdout.read(int(p.stdout.readline().split(b"\t")[1]))

    ask("open", T.join([python, "", state + "/main.py"]))
    types, rows = {}, {}
    until = time.time() + 300  # (asked for again only when ten times as long has passed as it took)
    while time.time() < until:
        time.sleep(0.5)
        ask("refresh", NL + T.join(["0", "0", "30000", "30000", "2", "", "150"]))
        if not os.path.exists(told):
            continue
        before, types, rows = types, {}, {}
        for line in open(told, errors="replace"):
            f = line.rstrip(NL).split(T)
            if f[0] == "T" and f[1] != "no object":
                types[f[1]] = int(f[2]), int(f[3])
            elif f[0] == "R":
                rows[f[1]] = tuple(int(n) for n in f[2:5])
        # its last objects are there, and nothing was made since the look before
        if types.get("builtins.memoryview", (0,))[0] >= 200 and types == before:
            break
    p.stdin.write(b"quit\t0\n")
    p.stdin.close()
    p.wait(10)
    return types, rows


for how in [{}, {"PYTHONMALLOC": "malloc"}, {"PYTHONMALLOC": "debug"}]:
    types, rows = asked(**how)
    off = [(k, types[k], rows.get(k)) for k in types if rows.get(k) != (*types[k], 0)]
    if off or len(types) < 20:
        wrong.append(f"{how}: {len(off)} of {len(types)} types (counted; their rows, and how many of them wrong): {off[:6]}")
    # (what is counted at all: a list of five and its table, 56 and 40 bytes)
    count, size = types.get("builtins.list", (0, 0))
    if count < 1000 or size < 1000 * 96:
        wrong.append(f"{how}: lists with their tables: {count}, {size}")
    if "-v" in sys.argv:
        print(how, len(types), {k.split(".")[1]: (types[k], round(types[k][1] / types[k][0])) for k in types if k.split(".")[1] in ("Order", "Slotted", "Grown", "list", "dict", "bytearray", "memoryview", "deque")})
shutil.rmtree(state, ignore_errors=True)
print("; ".join(wrong)[:4000], end="")
sys.exit(1 if wrong else 0)
