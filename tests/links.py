#!/usr/bin/env python3
"""links.py HEAPPOPOTAMUS PROGRAM SOURCE PLAIN [attached]: what a box is in the source (`is`), which boxes are of some lines (`where`), and the
files these may name (`paths`), in every grain, of tests/code_from.cc; PLAIN: a program without debug info.
`attached`: programs that run already, before they made anything, and after (needs the rights). Prints what isn't so"""
import os, re, subprocess, sys, tempfile, time

hp, program, source, plain, *how = sys.argv[1:]
attached = how == ["attached"]
NOTHING = "none known from here (attached: some callers are missing)" if attached else "nothing alive from here"
T, NL = "\t", "\n"
wrong = []
at = {m[1]: n for n, l in enumerate(open(source), 1) if (m := re.search(r"// at: (\w+)", l))}


def expect(what, true, shown=""):
    if not true:
        wrong.append(f"{what}: {str(shown)[:500]!r}")


class Session:
    def __init__(self, program, grain, late=False):
        self.its = subprocess.Popen([program] + ([] if late else ["late"])) if attached else None
        time.sleep((1 if late else 0.3) if attached else 0)
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=dict(os.environ, XDG_STATE_HOME=tempfile.mkdtemp()))
        self.opened = self.ask("open", (str(self.its.pid) if attached else os.path.abspath(program)) + T + grain).split(T)
        time.sleep(5 if attached and not late else 1)
        self.look()

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        return self.p.stdout.read(int(self.p.stdout.readline().decode().rstrip(NL).split(T)[1])).decode()

    def look(self, sel=""):
        for _ in range(2):
            self.ask("refresh", NL + T.join(["0", "0", "30000", "30000", "2", sel, "150"]))
        rows = [l.split(T) for l in self.ask("index-delta", "0").split(NL)]
        self.nodes = {f[1]: f[7] for f in rows if f[0] == "n"}
        self.lit = {f[1] for f in rows if f[0] == "a" and f[2] == "lit"}
        self.paths = [f[3] for f in rows if f[0] == "a" and f[1] == "." and f[2] == "paths"]

    def is_(self, *body):
        return [l.split(T) for l in self.ask("is", T.join(body)).split(NL)]

    def where(self, *asked, most=500):
        body = NL.join([str(most)] + [T.join(("file", source) + tuple(str(x) for x in a)) if type(a) is tuple else a for a in asked])
        got = self.ask("where", body).split(NL)
        return got[0], [l.split(T) for l in got[1:]]

    def end(self):
        self.p.stdin.write(b"quit\t0\n")
        self.p.stdin.close()
        self.p.wait(20)
        if attached:
            time.sleep(0.3)
            expect("the program lives on", self.its.poll() is None, self.its.poll())
            self.its.kill()
            self.its.wait()


def tops(rows, n="0"):
    return {r[2]: tuple(r[3:]) for r in rows if r[0] == "at" and r[1] == n and "/" not in r[2] and not r[2].startswith("0x")}


s = Session(program, "site")
expect("the flags", {"is", "where"} <= set(s.opened[2].split()), s.opened)
expect("the root says that it has paths", len(s.paths) == 1 and s.paths[0], s.paths)
hub = next((i for i in s.nodes if i.startswith("site-hub_new")), "")
places = [(f[1].rsplit("/", 1)[-1], int(f[2]), int(f[3]), f[4]) for f in s.is_(hub) if f[0] == "file"]
own = source.rsplit("/", 1)[-1]
expect("a call site is its line, then its caller's", (own, at["hub"], at["hub"], "hub_new") in places and (own, at["main"], at["main"], "main") in places
       and places.index((own, at["hub"], at["hub"], "hub_new")) < places.index((own, at["main"], at["main"], "main")), places)
expect("at most 16", len(places) <= 16, places)
expect("the program itself is no place", s.is_(".")[0][0] == "none", s.is_("."))
expect("a box nobody knows", s.is_("no/such")[0][0] == "none", s.is_("no/such"))

more, rows = s.where((at["hub"], at["hub"]))
expect("a line's call site, all of it", more == "0" and tops(rows).get(hub, ("",))[0] in ("1", "0.5") or float(tops(rows).get(hub, ("0",))[0]) > 0.3, rows[:4])
expect("every box is one that can be shown", all(r[2] in s.nodes or r[2].startswith("site-") for r in rows), rows[:4])
more, rows = s.where((at["main"], at["main"]))
expect("a caller's line is only by way of something nearer", tops(rows) and all(v[1:] == ("through",) for v in tops(rows).values()), rows[:4])
more, rows = s.where((1, 3, "leaf_new"))
expect("a line that has moved, by its name", tops(rows) and all("moved" in v[-1].split() for v in tops(rows).values()), rows[:4])
for line, name in ((at["hub"], "hub_new"), (at["wrapper"], "my_memory"), (at["leaf"], "leaf_new")):
    more, rows = s.where((line, line, name))
    expect(f"a line in a function, with its name, has not moved ({name})", tops(rows) and not any("moved" in " ".join(v) for v in tops(rows).values()), rows[:4])
more, rows = s.where((at["gone"], at["gone"], "gone"))
expect("a line in a function that has nothing alive", rows == [["none", "0", NOTHING]], rows[:4])
more, rows = s.where((at["gone"], at["gone"]), (1, 3), f"file{T}/no/such/file.cc{T}1{T}9", f"example.org/tree{T}x{T}y", (at["lambda"], at["lambda"]))
expect("nothing alive, no code, not known, another kind, and a place, in one question",
       rows[:2] == [["none", "0", NOTHING], ["none", "1", "no code from these lines is in this program"]] and {r[1] for r in rows[2:]} == {"4"}, rows[:5])
more, rows = s.where((0, 0), most=2)
expect("more than asked for", more == "1" and len(rows) == 2, (more, rows))
expect("nothing asked", s.where()[0] == "0" and not s.where()[1])

files = s.ask("paths", "2000").split(NL)
expect("the files it may name", source in files[1:] and int(files[0]) == len(files) - 1, files[:4])
few = s.ask("paths", "3").split(NL)
expect("none of heappopotamus' own", not any("heap_tap" in f or "/tap" in f for f in files), files[:4])
expect("a few of them", few[0] == files[0] and len(few) == 1 + min(3, int(files[0])), few)

for grain in ("address", "type", "shape", "site"):
    s.ask("grain", grain)
    s.look()
    more, rows = s.where((at["leaf"], at["leaf"]))
    boxes = [r for r in rows if r[0] == "at"]
    expect(f"by {grain}: a line has its boxes", boxes and all(0 < float(r[3]) <= 1 for r in boxes) and all(r[2] in s.nodes for r in boxes[:1]), rows[:4])
    said = [f[2] for r in boxes[-1:] for f in s.is_(r[2]) if f[0] == "file"]
    expect(f"by {grain}: and such a box is that line", str(at["leaf"]) in said, (boxes[-1:], s.is_(boxes[-1][2]) if boxes else ""))
    if grain == "type":
        expect("the type that the line makes, all of it", any(s.nodes.get(r[2], "").startswith("Leaf") and float(r[3]) > 0.8 for r in boxes), rows[:6])
    if grain == "type":
        leaf = boxes[-1][2]
        expect("a type is where it is declared, and then where it is made", s.is_(leaf)[0] == ["file", source, str(at["type"]), str(at["type"]), "Leaf"] and len(s.is_(leaf)) > 1, s.is_(leaf)[:2])
        for asked, words in [((at["type"], at["type"] + 2, "Leaf"), ()), ((at["type"], at["type"]), ()), ((1, 3, "Leaf"), ("moved",))]:
            more, rows = s.where(asked)
            expect(f"a type's declaration {asked}", ["at", "0", leaf, "1", *words] in rows and all(r[2].startswith("type/Leaf/") for r in rows), rows[:4])  # (and Leaf[])
        s.ask("grain", "site" + T + boxes[-1][2])
        s.look()
        expect("a C++ type chosen is marked by call site", "site-my_memory" in s.lit, sorted(s.lit)[-3:])
        s.ask("grain", grain)
s.end()

s = Session(plain, "site")
site = next((i for i in s.nodes if i.startswith("site-") and "/" not in i and not i.startswith("site-(")), "")
expect("without debug info", s.is_(site) == [["none", "no line is known: built without debug info"]], (site, s.is_(site)))
s.end()
if attached: # (all was made before: nobody saw from where, and that isn't said to be nothing alive)
    s = Session(program, "site", late=True)
    more, rows = s.where((at["hub"], at["hub"]), (1, 3))
    expect("made before: not known from where", rows == [["none", "0", NOTHING], ["none", "1", "no code from these lines is in this program"]], rows[:4])
    found = next((i for i, name in s.nodes.items() if name.startswith("not seen being allocated")), "")
    expect("nor of the box of those", found and s.is_(found)[0][0] == "none", (found, s.is_(found)))
    s.ask("grain", "type")
    s.look()
    more, rows = s.where((at["type"], at["type"] + 2, "Leaf"))
    leaves = [r[2] for r in rows if r[0] == "at"]
    expect("a type is known all the same", leaves and s.is_(leaves[0])[0] == ["file", source, str(at["type"]), str(at["type"]), "Leaf"], rows[:4])
    s.end()
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
