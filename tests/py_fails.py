#!/usr/bin/env python3
"""py_fails.py HEAPPOPOTAMUS PYTHON PLUGIN: a Python program whose memory can't be read now and then, as when it ends while it is
looked at: its values are asked for, and nothing breaks. PLUGIN: tests/python_rt.c, built. Prints what is wrong; exits 1 if
anything is."""
import os, re, shutil, subprocess, sys, tempfile, time

PROGRAM = '''import collections, time
class Slot:
    __slots__ = ("a", "b")
    def __init__(self, i): self.a = i; self.b = str(i)
class P:
    def __init__(self, i):
        self.name = "n%d" % i; self.at = [i, i + 1]; self.d = {"k": i}; self.s = {i, i + 1000}; self.big = 1 << 200; self.x = Slot(i)
class Text(str): pass
class Pair(collections.namedtuple("Pair", "one two")): pass
keep = [P(i) for i in range(200)]
more = [type("P%d" % i, (P,), {}) for i in range(10)]
keep += [kind(i) for kind in more for i in range(20)]
queues = [collections.deque(range(300)) for i in range(5)]
texts = [Text("\\u20ac" * 80) for i in range(20)]
pairs = [Pair(i, [i]) for i in range(20)]
wrong = [ValueError("x", i) for i in range(20)]
while True: time.sleep(1000)
'''
hp, python, plugin = sys.argv[1:4]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
os.makedirs(state + "/runtimes")
shutil.copy(plugin, state + "/runtimes/python.so")
open(state + "/main.py", "w").write(PROGRAM)
told = state + "/told"
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                     env=dict(os.environ, XDG_STATE_HOME=state, HEAPPOPOTAMUS_RUNTIMES=state + "/runtimes", PY_TOLD=told,
                              PY_FAILS="100", PYTHONDONTWRITEBYTECODE="1"))
values = 0
try:
    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        p.stdout.read(int(p.stdout.readline().split(b"\t")[1]))

    ask("open", T.join([python, "", state + "/main.py"]))
    until = time.time() + 300
    while time.time() < until and values < 2000:
        time.sleep(0.5)
        ask("refresh", NL + T.join(["0", "0", "30000", "30000", "2", "", "150"]))
        found = re.search(r"^F\t(\d+)$", open(told, errors="replace").read() if os.path.exists(told) else "", re.M)
        values = int(found[1]) if found else 0
    p.stdin.write(b"quit\t0\n")
    p.stdin.close()
except (IndexError, ValueError, OSError):
    pass  # (it ended: its code says so)
err = p.stderr.read().decode(errors="replace")
code = p.wait(30)
shutil.rmtree(state, ignore_errors=True)
wrong = code != 0 or values < 2000
if wrong:
    print(f"exit {code}, {values} values asked for; {err[:600]}", end="")
sys.exit(1 if wrong else 0)
