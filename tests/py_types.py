#!/usr/bin/env python3
"""py_types.py HEAPPOPOTAMUS PYTHON: a Python heap by type, where the numbers are known (toys/heap.py). Prints what is
wrong; exits 1 if anything is."""
import os, re, shutil, subprocess, sys, tempfile, time

hp, python = sys.argv[1:3]
toy = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "toys", "heap.py")
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
wrong = []


def expect(what, ok, got=""):
    if not ok:
        wrong.append(f"{what}: {str(got)[:500]!r}")


class Session:
    def __init__(self, *args, **env):
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  env=dict(os.environ, XDG_STATE_HOME=state, PYTHONDONTWRITEBYTECODE="1", **env))
        self.opened = self.ask("open", T.join([python, "", toy, *args])).split(T)

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        head = self.p.stdout.readline().decode().rstrip(NL).split(T)
        return self.p.stdout.read(int(head[1])).decode(errors="replace")

    def look(self):
        self.told = self.ask("refresh", NL + T.join(["0", "0", "30000", "30000", "2", "", "150"]))
        self.names, self.growing, self.layers = {}, set(), set()
        for line in self.ask("index-delta", "0").split(NL):
            f = line.split(T)
            if f[0] == "n":
                self.names[f[1]] = f[7]
            elif f[0] == "a" and f[2] == "growing":
                self.growing.add(f[1])
            if f[0] == "a" and (f[2].startswith("layer:") or f[2] == "spread"):
                self.layers.add(f[2])

    def ready(self, key):
        """until all that the toy makes was counted. Its last object is there before what it holds is, and the types are asked for
        again only when ten times as long has passed as they took: on a slow machine that is a while"""
        until = time.time() + 300
        while time.time() < until:
            time.sleep(0.25)
            self.look()
            held = re.search(r"holds ([0-9.]+) MB$", self.names.get(key, ""))
            if held and float(held[1]) >= 5.7: # (what is asked for below: 5.4 was seen on a slow arm64)
                break
        time.sleep(1)
        self.look()

    def end(self):
        self.p.stdin.write(b"quit\t0\n")
        self.p.stdin.close()
        self.p.wait(10)


# as Python keeps its small objects itself, and with all of them malloc's: the same heap
for how in [{}, {"PYTHONMALLOC": "malloc"}]:
    s = Session(**how)
    expect("the grain is offered", s.opened[-1].startswith("type "), s.opened)
    s.ready("type/heap_shop.Wide")
    says = lambda key: s.names.get("type/" + key, "")
    for key, name in [("__main__.Person", "Person  x3,000  "), ("__main__.Address", "Address  x3,000  "), ("__main__.Slotted", "Slotted  x5,000  "),
                      ("__main__.Box", "Box  x40  "), ("heap_shop.Order", "Order  x700  "), ("heap_shop.Wide", "Wide  x1  ")]:
        expect(f"{how} {key}", says(key).startswith(name), says(key) or [n for n in s.names if key.split(".")[1] in n])
    expect(f"{how}: the program's modules, and Python's apart", {"own/__main__", "own/heap_shop", "libraries/builtins"} <= set(s.names) and "own/builtins" not in s.names, list(s.names)[:9])
    # 3 MB of bytes, and 100,000 numbers of 24 bytes in a list of 800 KB: big ones are malloc's in any case
    held = re.search(r"holds ([0-9.]+) MB$", says("heap_shop.Wide"))
    expect(f"{how}: what a class of its own holds", held and 5.7 <= float(held[1]) <= 7.2, says("heap_shop.Wide"))
    held = re.search(r"holds ([0-9]+) KB$", says("__main__.Box"))
    expect(f"{how}: of a list the strings in it, too", held and 230 <= int(held[1]) <= 320, says("__main__.Box"))
    expect(f"{how}: how tight things lie isn't counted for Python, so the layer isn't offered", s.layers == {"layer:memory", "layer:growing"}, s.layers)
    text = s.ask("files", "type/__main__.Address" + T + "1" + T + "type").split(T)[2].replace("\\n", NL)
    expect(f"{how}: who points to it", re.search(r"pointed to by\ntype .*\n__main__\.Person +3,000 +3,000 .*\n\n", text) and "collection" not in text, text)
    parts = {l.split(T)[2]: int(re.search(r"(\d+) bytes:", l)[1]) for l in s.told.split(NL) if l.startswith("stat" + T + "memory")}
    rss = re.search(r"  ([0-9.]+) MB in memory", s.names["."])
    expect(f"{how}: the parts come to what it has in memory", rss and abs(sum(parts.values()) / 2**20 - float(rss[1])) < 2, [parts, s.names["."]])
    s.end()

s = Session("leak")
s.ready("type/heap_shop.Wide")
until = time.time() + 200  # (growing is told after some counts, and on a slow machine these are far apart)
for k in range(200):
    time.sleep(1)
    s.look()
    if k >= 20 and (s.growing or time.time() > until):
        break
expect("a leak: the class that is made, and not the strings it holds", s.growing == {"type/__main__.Box", "own/__main__"}, s.growing)
s.end()
shutil.rmtree(state, ignore_errors=True)
print("; ".join(wrong)[:4000], end="")
sys.exit(1 if wrong else 0)
