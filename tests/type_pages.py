#!/usr/bin/env python3
"""type_pages.py HEAPPOPOTAMUS PROGRAM: a C program's box of a type is one of chunks: C's own bytes, table and panel, with what can
be changed; and who holds a chunk is said of all (PROGRAM: tests/type_pages.c, built with -g). Prints what is wrong."""
import os, re, shutil, subprocess, sys, tempfile, time

hp, program = sys.argv[1:3]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
wrong = []


def expect(what, true, shown=""):
    if not true:
        wrong.append(f"{what}: {str(shown)[:700]!r}")


def unescape(t):
    return re.sub(r"\\(.)", lambda m: {"t": "\t", "n": "\n"}.get(m[1], m[1]), t)


class Session:
    def __init__(self, grain):
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state))
        self.opened = self.ask("open", program + T + grain)
        time.sleep(1.2)
        for _ in range(3):
            self.ask("refresh", NL + T.join(["0", "0", "30000", "30000", "2", "", "150"]))
            time.sleep(0.3)
        self.nodes, self.a = {}, {}
        for line in self.ask("index-delta", "0").split(NL):
            f = [unescape(x) for x in line.split(T)]
            if f[0] == "n":
                self.nodes[f[1]] = f[7]
            elif f[0] == "a":
                self.a[f[1], f[2]] = f[3]

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        return self.p.stdout.read(int(self.p.stdout.readline().decode().rstrip(NL).split(T)[1])).decode()

    def files(self, *asked):
        back = self.ask("files", T.join(asked)).rstrip(NL).split(T)
        return unescape(back[2]), [[unescape(f) for f in x.split(T)] for x in unescape(back[3]).split(NL) if x]

    def box(self, name):
        return next((i for i, v in self.nodes.items() if v.startswith(name + "  ")), "")

    def end(self):
        self.p.stdin.write(b"quit\t0\n")
        self.p.stdin.close()
        self.p.wait(10)


s = Session("")
expect("a program with debug info opens on its types, and they are the first grain", "type site address shape" in s.opened and s.box("Cat").startswith("type/"), (s.opened, list(s.nodes)[:9]))
cat = s.box("Cat")
expect("its tabs are those of a box of chunks, with as many pages", s.a.get((cat, "tabs")) == "bytes\t3\t\tpanel tint parts aside\nvalues\t3\t\tpanel tint parts\ntype\t1\t\ttint\nhalt when\t1\t\ttint", (s.nodes.get(cat), s.a.get((cat, "tabs"))))
text, spans = s.files(cat, "1", "bytes")
expect("its bytes, each chunk under its type", text.startswith("250 chunks, by address") and text.count(NL + "Cat  0x") > 90, text[:200])
expect("to be changed there", len([x for x in spans if len(x) > 7 and x[7]]) > 1000, len(spans))
text, spans = s.files(cat, "3", "values")
expect("the table's last page", len(re.findall(r'^0x\S+ +"cat 2\d\d" ', text, re.M)) == 50 and not s.files(cat, "4", "values")[0], text[:300])
text, spans = s.files(cat, "1", "values")
rows = {m[2]: m[1] for m in re.finditer(r'^(0x\S+) +"(cat \d+)" ', text, re.M)}
age = next(x for x in spans if len(x) > 7 and x[7] and x[5].startswith("age = 7 ") and x[4].endswith("@" + rows["cat 7"][2:]))
done = s.ask("edit", T.join(["write", age[7], "", "93"]))
expect("a value changed in the table", re.search(r'^0x\S+ +"cat 7" +93 ', s.files(cat, "1", "values")[0], re.M), done)
text, spans = s.files(cat, "1", "values", "panel", "+0@" + rows["cat 7"][2:])
expect("beside it C's panel", all(f"\n{part}\n" in text for part in ("fields", "read as", "source", "held by")) and "struct Cat" in text and "pointers" not in text, text[:500])
expect("who holds it is said, though no chunk is on screen: the cat before it, by its field", re.search(r"^held by\ntype +by its field +itself\nCat +next ", text, re.M), text[-300:])
expect("the ways on lead to objects", all(x[6].startswith("object/") for x in spans if len(x) > 6 and x[6]) and any("/Cat/" in x[6] for x in spans if len(x) > 6), [x for x in spans if len(x) > 6 and x[6]][:4])
# one of them alone: the editor of its type, for that one, and changed there as there
one = next(x[6] for x in spans if len(x) > 6 and x[6].startswith("object/") and x[0] == "2")
its, cells = s.files(one, "1", "bytes")
beside, _ = s.files(one, "1", "bytes", "panel", "")
expect("one object's page is its bytes", re.match(r"Cat, \d+ B at " + rows["cat 7"] + "\n +00 01 ", its) and its.count("\n+0") > 1, its[:300])
expect("beside it all that stands beside its type's, but the way to itself", beside == re.sub("^its own box: .*\n", "", text, flags=re.M), (beside[:300], text[:300]))
age = next(x for x in cells if len(x) > 7 and x[7] and x[5].endswith("Cat.age = 93"))
done = s.ask("edit", T.join(["write", age[7], "", "94"]))
expect("a value changed there", re.search(r"^  age .* 94$", s.files(one, "1", "bytes", "panel", age[4])[0], re.M), done)
expect("it has no second page, and no table", not s.files(one, "2", "bytes")[0] and not s.files(one, "1", "values")[0] and not s.files(one, "2", "bytes", "panel", "")[0])
shelf = s.box("Shelf")
text, spans = s.files(shelf, "1", "bytes", "panel", "")
top = re.findall(r"^  (\w+) +0x", text.split("read as")[0], re.M)
expect("all of a struct's fields, also behind long arrays", top == ["name", "cats", "way", "many", "lines", "last"] and re.search(r"^  last .* 4711$", text, re.M), text[:900])
ways = [x for x in spans if len(x) > 11 and x[11]]
expect("a long array is in parts of a hundred, of bigger ones if there are many", re.search(r"^    \[200 to 249\] +0x\S+ +400 +Cat \* +50 of them$", text, re.M) and re.search(r"^    \[10000 to 19999\] ", text, re.M) and len(text.split(NL)) < 200, text[:900])
expect("each part leads to its first, and there is a cell for it there", len(ways) == 3 + 2 + 5 + 3 and all(any(len(y) > 4 and y[4] == x[11] for y in s.files(x[6], x[10], x[9])[1]) for x in ways), [x[6:] for x in ways])
to = next(x for x in ways if text.split(NL)[int(x[0]) - 1].startswith("    [10000 to 19999] "))
text, _ = s.files(to[6], to[10], to[9], "panel", to[11])
expect("there that part is gone into, to its numbers, and the others are as they were", re.search(r"^        \[10099\] +0x\S+ +2 +short( int)? +10099$", text, re.M) and "      [10100 to 10199]" in text and re.search(r"^  last .* 4711$", text, re.M), text[:900])
text, spans = s.files(shelf, "1", "bytes", "panel", next(x for x in ways if text.split(NL) and x[11].startswith("f") and x[10] == "1")[11])
expect("one that was opened stays open when another is, so that nothing jumps", re.search(r"^        \[10099\] ", text, re.M) and re.search(r"^      \[0\] +0x08 +8 +Cat \* ", text, re.M), text[:900])
lines = next(x for x in ways if x[11].startswith("f") and "l0" in s.files(x[6], x[10], x[9], "panel", x[11])[0] and "[299]" not in s.files(x[6], x[10], x[9], "panel", x[11])[0])
expect("texts, too", re.search(r'^      \[99\] +0x\S+ +8 +char\[8\] +"l99"$', s.files(lines[6], lines[10], lines[9], "panel", lines[11])[0], re.M), lines[6:])
unknown = next((i for i in s.nodes if i.startswith("type/?/")), "")  # (by the function that made it: main, if the compiler put the other into it)
expect("a box of what isn't known has its bytes, too", (s.a.get((unknown, "tabs")) or "").startswith("bytes\t1\t"), (unknown, s.a.get((unknown, "tabs"))))
text, _ = s.files(unknown, "1", "bytes", "panel", "")
expect("and what holds one", "held by" in text and "g_blob" in text, text[-400:])
# every box asked for in every way there is, also as an older window asks: an answer each time, and it goes on
for box in list(s.nodes):
    for asked in ("",), ("1",), ("1", "values"), ("1", "bytes"), ("1", "type"), ("1", "texts"), ("2", "values"), ("1", "values", "panel", "x"), ("1", "bytes", "panel", "+0@1"):
        back = s.ask("files", T.join([box, *asked]))
        expect(f"an answer to {box} {asked}", back.startswith("t" + T), back[:80])
s.end()

s = Session("site")
expect("by call site as before, if that is asked for", "site-cat_new" in s.nodes, list(s.nodes)[:9])
s.end()
shutil.rmtree(state)
print("; ".join(wrong)[:4000], end="")
sys.exit(1 if wrong else 0)
