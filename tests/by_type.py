#!/usr/bin/env python3
"""by_type.py HEAPPOPOTAMUS PROGRAM PLUGIN: the map by type, of a runtime that is made up (tests/by_type_rt.c, built as
PLUGIN, taken for the runtime of PROGRAM, a toy with a function table_put). Prints what is wrong; exits 1 if anything
is."""
import os, re, shutil, subprocess, sys, tempfile, time

hp, program, plugin = sys.argv[1:4]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
own = os.path.join(state, "heappopotamus")
os.makedirs(own + "/allocators")
os.makedirs(own + "/runtimes")
open(own + "/allocators/fake.spec", "w").write("allocator fakert\ndetect table_put\ndescribe fake\n")
shutil.copy(plugin, own + "/runtimes/fake.so")
step = os.path.join(state, "step")
wrong = []


def expect(what, ok, got=""):
    if not ok:
        wrong.append(f"{what}: {str(got)[:600]!r}")


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T, "r": "\r"}.get(m[1], m[1]), s)


def say(n):
    open(step, "w").write(str(n))


class Session:
    def __init__(self, grain):
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state, FAKE_TYPES=step))
        self.opened = self.ask("open", program + T + grain).split(T)

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        head = self.p.stdout.readline().decode().rstrip(NL).split(T)
        return self.p.stdout.read(int(head[1])).decode()

    def worked(self):
        """ms of the processor's that heappopotamus has had"""
        f = open(f"/proc/{self.p.pid}/stat").read().rsplit(")", 1)[1].split()
        return (int(f[11]) + int(f[12])) * 1000 // os.sysconf("SC_CLK_TCK")

    def look(self, scale="0.05", sel="", flags=""):
        """a new look at the program, seen from far away or near, and the whole index after it"""
        self.told = self.ask("refresh", flags + NL + T.join(["0", "0", "30000", "30000", scale, sel, "150"]))
        self.take(self.ask("index-delta", "0"))

    def take(self, index):
        self.nodes, self.boxes, self.edges, self.a, self.labels = {}, {}, {}, {}, {}
        for line in index.split(NL):
            f = [unescape(x) for x in line.split(T)]
            if f[0] == "n":
                self.nodes[f[1]] = (f[2], f[7])
                expect(f"{f[1]} comes after its parent, or has none", f[1] == "." or f[2] in self.nodes, line)
            elif f[0] == "b":
                self.boxes[f[1]] = [float(x) for x in f[2:6]]
            elif f[0] == "e":
                self.edges[(f[2], f[3])] = int(f[4])
            elif f[0] == "a":
                self.a[(f[1], f[2])] = f[3]
            elif f[0] == "l":
                self.labels[f[1]] = f[3]

    def end(self):
        self.p.stdin.write(b"quit\t0\n")
        self.p.stdin.close()
        self.p.wait(10)


say(0)
s = Session("")
expect("the grain is offered, first", s.opened[3] == "type site address shape", s.opened)
s.look()
name = lambda i: s.nodes.get(i, ("", ""))[1]
expect("it opens by type without being asked to", name("own/Main") == "Main  1.8 MB, holds 6.0 MB", s.nodes)
expect("a type: how many, how much, in its module", s.nodes.get("type/Main.Node") == ("own/Main", "Node  x40,000  1.2 MB"), name("type/Main.Node"))
expect("the young ones are not among them, but beside", re.search(r"32 B each, dead ones among them until .* And 3,000 just made", s.labels.get("type/Main.Node", "")), s.labels.get("type/Main.Node"))
expect("one that has only young ones has no box", "type/Shop.Till.Receipt" not in s.nodes and "gone" not in s.nodes, name("type/Shop.Till.Receipt"))
expect("how to read the number", "The number after an x is how many" in s.labels.get(".", "") and not s.labels.get("own/Main"), s.labels.get("."))
expect("what was put off, by who made it", s.nodes.get("type/thunk/Main/0") == ("thunks", "total, Toy.hs:77  x12,000  281 KB"), name("type/thunk/Main/0"))
expect("by what a type is the program's own", "package main" in s.labels.get(".", ""), s.labels)
expect("how the places can be known", s.labels.get("thunks", "").startswith("Built with -places it says where. What was put off"), s.labels.get("thunks"))
for shut in ["libraries", "runtime", "rest", "thunks/libraries"]:
    expect(f"{shut} is there, and closed", shut in s.nodes and not [n for n, (up, _) in s.nodes.items() if up == shut], s.nodes)
expect("no box for a type of which there never was one", "type/Main.Never" not in s.nodes, list(s.nodes))
expect("no node for a chunk", not [n for n in s.nodes if n.startswith(("0x", "site-", "heap"))], list(s.nodes))
expect("the links, with their number; none to a type there isn't", s.edges == {("type/Main.Node", "type/Main.Node"): 39999, ("type/Main.Node", "type/Main.Leaf"): 41000, ("type/Main.Leaf", "libraries"): 500}, s.edges)
expect("what a type of the program's holds of the libraries'", name("type/Main.Leaf") == "Leaf  x41,000  641 KB, holds 6.0 MB" and name("own/Main") == "Main  1.8 MB, holds 6.0 MB", [name("type/Main.Leaf"), name("own/Main")])

# the first line adds up to what the kernel says, and so do the boxes: what is missing is said, too
parts = [l.split(T) for l in s.told.split(NL) if l.startswith("stat" + T + "memory" + T)]
sizes = {unescape(p[2]): int(re.search(r"^(\d+) bytes", unescape(p[-1]))[1]) for p in parts}
expect("its parts are said, the most first", {"by type", "just made", "C's", "the program's file and its libraries"} <= set(sizes) and list(sizes.values()) == sorted(sizes.values(), reverse=True), sizes)
expect("by type is what outlived a collection", sizes.get("by type") == 10056172 and sizes.get("just made") == 1777600, sizes)
expect("and in a sentence", s.labels.get(".", "").startswith("9.6 MB by type, "), s.labels.get("."))

# gone into, the closed boxes say what is in them; selected, too
far = dict(s.boxes)
s.look(scale="2")
expect("near, all is there", {"type/GHC.Types.:", "libraries/Data.Map.Internal", "type/STACK", "c", "files", "young", "room/kept for later", "unread"} <= set(s.nodes), list(s.nodes))
expect("a key with what a record is made of", s.nodes.get("type/odd\tkey\n\\") == ("libraries/(no module)", "a\tb\\  x3  300 B"), [n for n in s.nodes if "odd" in n])
expect("nothing moved by it", all(s.boxes[n] == far[n] for n in far), [(n, far[n], s.boxes.get(n)) for n in far if s.boxes.get(n) != far[n]])
for n, (up, _) in s.nodes.items():
    if up:
        x, y, w, h = s.boxes[n]
        expect(f"{n} is inside its box", x >= 0 and y >= 0 and x + w <= s.boxes[up][2] and y + h <= s.boxes[up][3], [s.boxes[n], s.boxes[up]])
kids = {}
for n, (up, _) in s.nodes.items():
    kids.setdefault(up, []).append(n)
for up, ns in kids.items():
    for i, a in enumerate(ns):
        for b in ns[i + 1:] if up else []:
            (ax, ay, aw, ah), (bx, by, bw, bh) = s.boxes[a], s.boxes[b]
            expect(f"{a} and {b} do not overlap", ax + aw <= bx or bx + bw <= ax or ay + ah <= by or by + bh <= ay, [s.boxes[a], s.boxes[b]])
s.look(sel="type/GHC.Types.I#")
expect("selected, its box is open", "type/GHC.Types.I#" in s.nodes and "type/STACK" not in s.nodes, list(s.nodes))
s.look()
found = s.ask("find", "10" + T + "data.map")
expect("a type in a closed box is found by its name", "libraries/Data.Map.Internal" in found, found)

# a type's page
text, spans = [unescape(x) for x in s.ask("files", "type/Main.Leaf" + T + "1" + T + "type").rstrip(NL).split(T)[2:4]]
expect("a type's page: what points to it", text.startswith("Main.Leaf  a type, the program's own" + NL + "41,000 outlived a collection, 641 KB, 16 B each" + NL + "those that nobody uses any more are among them until all of the heap is collected" + NL + "about 6.0 MB of the libraries' types are held through these" + NL) and re.search(r"^pointed to by\ntype +pointers +of these +bytes\nMain\.Node +41,000 +43,000 +1\.3 MB$", text, re.M) and re.search(r"^points to\ntype .*\nGHC\.Types\.: +500 ", text, re.M), text)
expect("with a way there", any(x.split(T)[5:7] == ["", "type/Main.Node"] for x in spans.split(NL)), spans)
expect("the tabs are said: its bytes first, as in C", s.a.get(("type/Main.Leaf", "tabs")) == "bytes\t410\t\tpanel tint parts aside\nvalues\t410\t\tpanel tint parts\ntype\t1\t\ttint", s.a.get(("type/Main.Leaf", "tabs")))
for asked in ["type/Main.Leaf" + T + "2" + T + "type", "own/Main" + T + "1" + T + "type", "type/none" + T + "1" + T + "type", "type/Main.Leaf" + T + "411" + T + "bytes", "own/Main" + T + "1" + T + "bytes", "type/Main.Leaf" + T + "1"]:
    expect(f"no page: {asked}", s.ask("files", asked).split(T)[2] == "", asked)

# its objects, a row each, a hundred on a page
def files(*asked):
    back = s.ask("files", T.join(asked)).rstrip(NL).split(T)
    return unescape(back[2]), [[unescape(f) for f in x.split(T)] for x in unescape(back[3]).split(NL) if x]


text, spans = files("type/Main.Node", "1", "values")
rows = text.split(NL)
expect("how its values are to be read", rows.pop(1) == "A Letter looks like a number here.", rows[:3])
expect("the table of its objects", rows[0].startswith("1 to 100 of 43,000, as they lie in memory at this moment") and "1, 2, 3: fields as they lie in memory" in rows[0] and re.match(r"#    left +number +title +4 +bytes$", rows[2]), rows[:4])
expect("a row: values, a link's name, what isn't computed", re.match(r'1 +Node 1 +0 +"no\. 0" +0\.5 +32$', rows[3]) and re.match(r'2 +Node 3 +1 +"no\. 1" +not computed yet +32$', rows[4]), rows[3:5])
expect("columns under their names", len({len(r) for r in rows[3:103]}) == 1 and rows[2].index("number") == rows[3].index("0 "), rows[2:4])
expect("a long value is cut, and how long it is stands there", '  "a title that is much longe..." 54  ' in rows[6] and re.search(r'  "first line\\nand then a..." 30,000  ', rows[7]) and max(len(r) for r in rows[3:]) < 100, rows[6:8])
expect("a list that says how many it has", re.search(r"  7 of them  +\"no", rows[10]), rows[10])
expect("one of which its length isn't known", "  [0, 1, 2, 3, 4...  " in rows[9], rows[9])
text, _ = files("type/Main.Node", "1", "values", "panel", "f2@5004.0")
whole = text.split("value\n", 2)[-1].split("\n\nheld by")[0].split(NL)
expect("the one stood on is there whole, in its lines, and how much more there is", "\nvalue\nfirst line\n\nthird" in text and len(whole[2]) > 19000 and whole[-1] == "  and 10,001 more", [w[:80] for w in whole])
text, _ = files("type/Main.Node", "1", "values", "panel", "f2@5005.0")
expect("one that its runtime said whole, too", "\nvalue\n\"one that is said whole" in text and "table of fields\"\n" in text and "more\n" not in text, text)
for cell in "f1@5004.0", "f2@5006.0", "f2@5003.0", "o@5004.0":
    text, _ = files("type/Main.Node", "1", "values", "panel", cell)
    expect(f"and beside {cell} no such part", "\nvalue\n" not in text, text)
cells = {x[4]: x for x in spans if len(x) > 4 and x[4]}
expect("cells known by the mark, wherever the object is", "f1@5001.0" in cells and "o@5001.0" in cells, list(cells)[:6])
expect("a click on a cell chooses it: none is a link", not [x for x in spans if len(x) > 6 and x[6]], spans[:9])
expect("all of a row is a cell: its number and its size are the object's", len([x for x in spans if len(x) > 4 and x[4] == "o@5001.0"]) == 2, spans[:20])
expect("and each column's name", [x[4] for x in spans if x[3] == "6"] == ["c#", "c0", "c1", "c2", "c3", "cbytes"], [x for x in spans if x[3] == "6"])
for head, says in [("c#", r"^#  which one of them"), ("c1", r"^number  a field; on this page 100 of them, 100 different$"), ("c0", r"^left  a field.*\n(.*\n)*  Node +\d+$"), ("cbytes", r"^bytes  what each takes, with what belongs to it alone.* On this page 3\.\d KB$"), ("c9", "none could be read")]:
    text, _ = files("type/Main.Node", "1", "values", "panel", head)
    expect(f"beside the column's head {head}", re.search(says, text, re.M), text)
expect("beside no cell: the page's first", files("type/Main.Node", "1", "values", "panel", "")[0].startswith("Node 0  32 bytes"), files("type/Main.Node", "1", "values", "panel", "")[0])
expect("what is put off says who made it", "made by total, Toy.hs:77" in cells["f3@5001.0"][5], cells["f3@5001.0"])
text, _ = files("type/Main.Node", "400", "values")
expect("the last page", text.startswith("39,901 to 40,000 of ") and text.rstrip().split(NL)[-1].startswith("40,000 "), text[-120:])
expect("and none after it", files("type/Main.Node", "401", "values")[0] == "", "")

# beside a cell: the object, whole
text, spans = files("type/Main.Node", "1", "values", "panel", "f3@5001.0")
expect("the panel: its fields", re.search(r"^Node 1  32 bytes, only to look at: the collector moves it\n\nfields\n", text) or re.search(r"^name +offset +size +type +value\n +header .*\n +left .* - +Node 3\n(    +.*\n)+  number .* - +1\n  title .* - +\"no\. 1\"\n  4 .*total, Toy\.hs:77 +not computed yet$", text, re.M), text)
inner = re.findall(r"^( +)(left|number) +0x\S+ +8 .*?(\S+(?: \d+)?)$", text, re.M)
expect("a record in a record: its fields under it, further in, and so on for three levels", inner == [("  ", "left", "Node 3"), ("    ", "left", "Node 7"), ("      ", "left", "Node 15"), ("        ", "left", "Node 31"), ("        ", "number", "15"),
       ("      ", "number", "them"), ("    ", "number", "3"), ("  ", "number", "1")], inner)
keys = [x[4] for x in spans if len(x) > 4 and x[4].startswith("f0/")]
expect("each such row by a key of its own", {"f0/1@5001.0", "f0/0/1@5001.0", "f0/0/0/1@5001.0"} <= set(keys) and all(keys.count(k) == 2 for k in keys), keys[:12])
expect("a field's name and value are its cell's in the table", len([x for x in spans if len(x) > 4 and x[4] == "f1@5001.0"]) >= 2, spans)
expect("the ways on are in the panel: the field's, and the object's own box", {"object/100000040.5001.0/Main.Node", "object/100000080.5003.0/Main.Node"} <= {x[6] for x in spans if len(x) > 6} or "", [x for x in spans if len(x) > 6 and x[6]])
expect("who holds it, by which field", re.search(r"^held by\ntype +by its field +itself\nNode +left +Node 0$", text, re.M), text)
expect("where what is put off was made", re.search(r"^source\nit was made by insert, Toy\.hs:41\n4 +total, Toy\.hs:77$", text, re.M), text)
expect("a way to the holder", [x for x in spans if len(x) > 6 and x[6] == "object/100000020.5000.0/Main.Node"], spans)
expect("and where nodes are made, how many at each, and the line itself", re.search(r"^made at +of them +bytes +the line\n *insert, by_type_rt\.c:\d+ +39,000 +1\.2 MB +out\[0\]\.line = __LINE__; .*\n *Lib, lib\.hs:7 +1,000 +31 KB +-$", text, re.M) and len(re.findall("^source$", text, re.M)) == 1, text)
files("type/Main.Leaf", "1", "values")
text, _ = files("type/Main.Leaf", "1", "values", "panel", "o@77.0")
expect("a place without a count is only where it may be", re.search(r"^source\nmay be made at +of them +bytes +the line\n *insert, .* - +- +out", text, re.M), text)
files("type/Main.Node", "1", "values")
text, _ = files("type/Main.Node", "1", "type")
expect("on the type's tab, too", re.search(r"^made at .*\n.*39,000", text, re.M) and text.index("made at ") < text.index("pointed to by"), text)
text, _ = files("type/Main.Node", "1", "values", "panel", "o@5000.0")
expect("what holds it and is no object", re.search(r"^held by\n.*\na thread's stack$", text, re.M), text)
text, spans = files("type/Main.Node", "1", "values", "panel", "o@5005.0")
expect("held by a library's cell alone: by whom that is held, up to one of the program's", re.search(r"^: +\+0x8 +\[1\]\n\nwhich is held by  Node  Node 0\n\n", text, re.M) and [x for x in spans if len(x) > 6 and x[6].endswith(".5000.0/Main.Node")], text)
text, _ = files("type/Main.Leaf", "1", "values", "panel", "o@0.0")
expect("a cell of a page that isn't the last one written, and nothing tells it from others: said so", "can't be told" in text and "leaf" not in text, text)
text, spans = files("type/Main.Leaf", "1", "values")
expect("line ends and tabs in values: a row stays a row", text.split(NL)[4:8] == [f"{i + 1}  leaf\\n{i}  last  16" for i in range(4)] and text.split(NL)[3] == "#  which    2     bytes", text)
expect("those that say the same are told apart on the page", list(dict.fromkeys(x[4] for x in spans if len(x) > 4 and x[4].startswith("o"))) == ["o@77.0", "o@77.1", "o@0.0", "o@0.1"], spans)
for cell, which in [("o@77.0", 0), ("o@77.1", 1), ("o@0.0", 2), ("f0@0.1", 3)]:
    text, _ = files("type/Main.Leaf", "1", "values", "panel", cell)
    expect(f"beside {cell} it is that one", f"leaf\\n{which}\n" in text, text)
    expect("a place that is no field stands beside the row alone, and isn't counted", re.search(r"^ +\(free\) .*kept\n +2 .*last", text, re.M), text)
text, _ = files("type/Main.Leaf", "1", "values", "panel", "o@0.1")
expect("the panel has no bytes: they are a tab", "bytes\\n" not in text and "7f 45" not in text, text)

# the same objects' bytes, as C's: a title over each, its fields with the keys they have in the table
text, spans = files("type/GHC.Types.I#", "1", "bytes")
rows = text.split(NL)
expect("bytes: their numbers, and a title over each", rows[2].split()[:3] == ["00", "01", "02"] and re.match(r"I#  0x[0-9a-f]+  24 B  0$", rows[3]) and rows[4].startswith("+0000  7f 45 4c 46") and rows[4].endswith(".ELF............") and re.match(r"I#  0x[0-9a-f]+  24 B  1$", rows[6]), rows[:8])
keys = [x[4] for x in spans if x[0] == "5" and len(x) > 4 and x[4]]
expect("the header, the field, and what is neither, each its key", keys == (["fh@99.0"] * 8 + ["f0@99.0"] * 8) * 2, keys)
expect("what is free after them is the object's", {x[4] for x in spans if x[0] == "6" and len(x) > 4 and x[4]} == {"o@99.0"}, spans[-20:])
expect("none can be written, none leads away", not [x for x in spans if len(x) > 6 and (x[6] or len(x) > 7 and x[7])], spans[:20])
text, _ = files("type/GHC.Types.I#", "1", "bytes", "panel", "fh@99.0")
expect("the panel beside a byte: its object, with the header a field", re.search(r"^  header +0x00 +8 +I#\n  1 +0x08 +8 +0$", text, re.M), text)
expect("records unpacked into it fold away under their name, too", re.search(r"^  at +unpacked here\n    x +1\n    to +unpacked here\n      a +2\n      b +3$", text, re.M), text)
text, _ = files("type/GHC.Types.I#", "1", "bytes", "panel", "")
expect("and on opening the first one's", text.startswith("I# 0  24 bytes") and "\nfields\n" in text, text)
odd = "type/odd\\tkey\\n\\\\"
text, spans = files(odd, "1", "bytes")
expect("what is nothing but its bytes: the content alone, wherever it is, and how much more there is", len(re.findall(r"^\+0000  ", text, re.M)) == 3 and len(re.findall(r"^\+0000  7f 45", text, re.M)) == 3 and re.search(r'  48 B  "a text"$', text, re.M) and "and 88 B more" in text and re.search(r"  1\.2 KB$", text, re.M), text)
text, _ = files(odd, "1", "values")
rows = text.split(NL)[3:7]
expect("objects of one class with different fields: under each name what has it", [re.split(" +", l) for l in rows] == [["#", "all", "only0", "only1", "only2", "bytes"], ["1", "0", "100", "64"], ["2", "1", "101", "64"], ["3", "2", "102", "200"]]
       and [rows[1].index("100"), rows[2].index("101"), rows[3].index("102")] == [rows[0].index(f"only{i}") for i in range(3)], rows)
text, _ = files(odd, "1", "values", "panel", "cbytes")
expect("the column of bytes: all that is counted for each", "On this page 328 B" in text, text)
text, _ = files(odd, "1", "values", "panel", "o@8a.0")
expect("and beside such a one both", re.search(r"  64 bytes, 200 with what belongs to it alone", text), text)
text, _ = files(odd, "1", "values", "panel", "c2")
expect("beside such a heading: only one has it", text.startswith("only1  a field; on this page 1 of them, 1 different"), text)
text, _ = files("type/Main.Leaf", "1", "bytes")
expect("an object and under it its content", text.count("(not readable)") == 4 and re.search(r"^content, 600 B\n\+0000  7f 45 4c 46 ", text, re.M) and text.rstrip().endswith("and 88 B more"), text)
text, _ = files("type/Main.Leaf", "1", "values", "panel", "o@0.0")
expect("one that says nothing, held by nothing", text.startswith("Leaf  16 bytes") and "nothing was found that holds it" in text, text)

# an object followed: a box of its own in its type's, for as long as one is with it
one = "object/100000040.5001.0/Main.Node"
before = dict(s.boxes)
s.look(sel=one)
expect("followed, it is on the map, and called what it says", s.nodes.get(one, " ")[1] == "Node 1" and s.a.get((one, "tabs")) == "bytes\t1\t\tpanel tint parts", s.nodes.get(one))
its = [one]
while its[-1] in s.nodes and s.nodes[its[-1]][0]:
    its.append(s.nodes[its[-1]][0])
expect("inside its type's box, which is where it was: in its own box, in its own thousand", all(s.boxes[n] == before[n] for n in before) and its[1].startswith("box/") and s.nodes[its[1]][1] == "1" and its[2:4] == ["thousand/1/Main.Node", "type/Main.Node"], its)
expect("over none beside it", all(s.boxes[n][0] + s.boxes[n][2] <= s.boxes[its[i + 1]][2] and s.boxes[n][1] + s.boxes[n][3] <= s.boxes[its[i + 1]][3] for i, n in enumerate(its[:3])) and not [n for n, (up, _) in s.nodes.items() if up == its[1] and n != one], [s.boxes[n] for n in its[:4]])
text, _ = files(one, "1", "bytes", "panel", "")
expect("its page", text.startswith("Node 1  32 bytes") and "held by" in text, text)
s.look(sel="object/9020.0.0/Main.Leaf")
expect("one that says nothing is called so", s.nodes.get("object/9020.0.0/Main.Leaf", " ")[1] == "this one", s.nodes.get("object/9020.0.0/Main.Leaf"))
s.look(sel="object/1.2.0/Main.Nothing")
expect("one of a type there isn't: nothing, and no harm", not [n for n in s.nodes if n.startswith("object/1.2.")], s.nodes)
files("type/Main.Leaf", "1", "type")
s.look()
expect("and goes when one leaves it", not [n for n in s.nodes if n.startswith("object/")], s.nodes)


def change(n):
    """the runtime says something else from now on: what the next look tells of it"""
    have = s.ask("index-delta", "0").split(NL)[0].split()[1]
    say(n)
    time.sleep(1.1)
    s.told = s.ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
    return [l.split(T) for l in s.ask("index-delta", have).split(NL) if l.startswith(("node" + T, "drop" + T))]


# a nursery that fills is no news, and nothing grows by it
marks = change(1)
kinds = {m[1]: m[2] if len(m) > 2 else "" for m in marks}
expect("only younger ones: nothing is called a change", kinds.get("type/Main.Node") == "shown" and "grew" not in kinds.values(), marks)
expect("a type that comes is new", kinds.get("type/Main.Late") == "new", marks)
before = dict(s.boxes)
kinds = {m[1]: m[2] if len(m) > 2 else "" for m in change(2)}
expect("what outlived a collection and is more: it grew", kinds.get("type/Main.Leaf") == "grew" and kinds.get("type/Main.Node") != "grew", kinds)
change(3)
s.look()
expect("a key said twice is one type", name("type/Main.Leaf") == "Leaf  x41,005  641 KB, holds 6.0 MB", name("type/Main.Leaf"))
expect("one that is gone keeps its box for a moment", s.nodes.get("type/Shop.Till.Item") == ("own/Shop.Till", "Item  x0  0 B"), s.nodes.get("type/Shop.Till.Item"))
expect("and all others theirs", all(s.boxes[n] == before[n] for n in before if n != "." and not n.startswith("own/")), [(n, before[n], s.boxes[n]) for n in before if s.boxes[n] != before[n]] )
time.sleep(5)
s.look()
expect("then it is among those that are gone, its module with it", name("gone") == "nothing now  0 B" and "own/Shop.Till" not in s.nodes and "type/Shop.Till.Item" not in s.nodes, s.nodes)
s.look(sel="type/Shop.Till.Item")
expect("which is a closed box", s.nodes.get("type/Shop.Till.Item") == ("gone", "Item  x0  0 B"), s.nodes.get("type/Shop.Till.Item"))
change(2)
s.look()
expect("and back in its place when there are some again", s.nodes.get("type/Shop.Till.Item") == ("own/Shop.Till", "Item  x120  4.7 KB") and "gone" not in s.nodes, s.nodes.get("type/Shop.Till.Item"))
change(3)
change(99)
s.look()
expect("when it can't say, what it said last stays", name("type/Main.Leaf") == "Leaf  x41,005  641 KB, holds 6.0 MB", s.nodes)

# the collector was there: all have moved, and the one followed is found again; two that say the same are not
text, _ = files(one, "1", "bytes", "panel", "")
expect("moved, and found again", text.startswith("Node 1  32 bytes"), text)
text, _ = files("object/9020.0.0/Main.Leaf", "1", "bytes", "panel", "")
expect("one that can't be told from others is not guessed, though there is another at its address", "can't be told" in text and "leaf" not in text, text)
text, _ = files("object/9000.77.0/Main.Leaf", "1", "bytes", "panel", "")
expect("nor one of two that say the same", "several that say the same" in text and "leaf" not in text, text)
say(98)
text, _ = files("type/Main.Node", "1", "values")
expect("while it is collected", "none could be read just now" in text, text)
say(99)

# paused, the map is as it was; and the other grains are as ever
say(2)
s.look(flags="paused")
expect("paused: not asked", name("type/Main.Leaf") == "Leaf  x41,005  641 KB, holds 6.0 MB", name("type/Main.Leaf"))
s.look()
s.ask("grain", "site")
s.look()
expect("by site: the modules, and in them the lines", "made/own/Main" in s.nodes and "own/Main" not in s.nodes and not any(n.startswith("type/main") for n in s.nodes), list(s.nodes)[:9])
s.ask("grain", "shape")
s.look()
s.ask("grain", "type")
s.look()
expect("and back", "own/Main" in s.nodes, list(s.nodes)[:9])
s.end()

# a leak, a nursery that fills and a room that is kept, all for a while: only the leak is said to be growing
say(10)
s = Session("type")
s.look()
for n in range(11, 24):
    change(n)
s.look()
growing = {i for (i, layer) in s.a if layer == "growing"}
expect("growing: the leak and its module, no room, nothing young", growing == {"type/Main.Leaf", "own/Main"}, growing)
s.look(scale="2")
growing = {i for (i, layer) in s.a if layer == "growing"}
expect("nor the numbers in its lists, which grew most, but are there because of it", growing == {"type/Main.Leaf", "own/Main"}, growing)
s.end()

# thousands of types: laid out and told in a moment, near (all of it said) as from far away
# (40 ms; with the sanitizers 350, on a full machine more. What went by the square of them would take many seconds)
say(1000)
s = Session("type")
for scale in ["0.05", "2"]:
    s.look(scale=scale)
    say(1001 if scale == "2" else 1000)
    time.sleep(1.1)
    before = s.worked()  # (by the processor's time: a busy machine makes a wait of it, and no work)
    s.ask("refresh", NL + T.join(["0", "0", "30000", "30000", scale, "", "150"]))
    took = s.worked() - before
    s.look(scale=scale)
    expect(f"5,000 types at {scale}: {took} ms", took < 1500 and (len(s.nodes) > 5000) == (scale == "2"), len(s.nodes))
    others = [n for n, (up, _) in s.nodes.items() if up == "others"]
    expect(f"many modules: those with little are in one box, {'open' if scale == '2' else 'closed'}", "others" in s.nodes and bool(others) == (scale == "2"), others[:3])
    if os.environ.get("TIMES"):
        print(scale, took, "ms", len(s.nodes), "nodes", file=sys.stderr)
s.end()

# a server that is used: the libraries' types come to be a hundred times what they were beside its many small modules,
# which must not end up as a strip of boxes without names
say(2000)
s = Session("type")
s.look()
for used in range(2001, 2005):
    change(used)
s.look()
_, _, w, h = s.boxes["."]
tops = [n for n, (up, _) in s.nodes.items() if up == "."]
expect("the map is as wide as a screen, more or less", 0.8 < w / h < 5, [w, h])
expect("no box so small beside the biggest that its name can't be read", all(s.boxes[n][2] * 5.1 >= max(s.boxes[m][2] for m in tops) for n in tops), [(n, s.boxes[n]) for n in tops])
expect("nor a crowd of them", len(tops) < 12, tops)
s.end()

# one that is opened as it starts, its types still to come: however often one looks meanwhile, no strip one box wide; and
# once all are there, nothing moves any more
for how, seconds in [("each second", range(13)), ("every three seconds", range(0, 13, 3)), ("twice, far apart", (0, 12))]:
    say(3000)
    s = Session("type")
    s.look()
    for second in seconds[1:]:
        change(3000 + second)
    s.look()
    _, _, w, h = s.boxes["."]
    expect(f"opened as it starts, looked at {how}: as wide as a screen, more or less", 0.8 < w / h < 5, [w, h, len(s.boxes)])
    expect("all its modules are there", len([n for n, (up, _) in s.nodes.items() if up == "."]) > 20, list(s.nodes)[:30])
    before = s.boxes
    for _ in range(3):
        s.look()
    expect(f"looked at {how}, then at rest: nothing moves", s.boxes == before, [(n, before.get(n), b) for n, b in s.boxes.items() if before.get(n) != b][:4])
    s.end()

# where its objects are no chunks, the title says so: by address and in the shape of all there is. The shape
# of what is reached from one chunk is of that alone
say(0)
s = Session("site")
s.look()
time.sleep(1)
s.look()
for grain in ("address", "shape"):
    s.ask("grain", grain)
    s.look()
    expect(f"{grain}: that the objects aren't among them", "is told by type (g)" in name("."), name("."))
s.ask("grain", "address")
s.look("9")
one = next((n for n in s.nodes if n.startswith("0x")), "")
s.look("9", one)
s.ask("grain", "shape")
s.look("9", one)
expect("the shape of one chunk says what it reaches", "reached from 0x" in name(".") and "told by type" not in name("."), [one, name(".")])
s.end()

# by call site a line's box opens as a type's does: its objects, a type after the other, and what is of no line as well
say(94)
s = Session("site")
for _ in range(3):
    s.look()
here = next((n for n, (_, name) in s.nodes.items() if name.startswith("grow, by_type_rt.c:12  x152")), "")
there = next((n for n, (_, name) in s.nodes.items() if name.startswith("Lib, lib.hs:7  x250")), "")
none = "made/own/Main/?"
expect("the lines' boxes", here and there and none in s.nodes, s.nodes)
tabs = lambda n: [t.split(T)[:2] for t in s.a.get((n, "tabs"), "").strip(NL).split(NL)]
expect("a line has its objects first, then what it made", tabs(here) == [["bytes", "3"], ["values", "3"], ["made", "1"]] and tabs(there) == [["bytes", "3"], ["values", "3"], ["made", "1"]], [tabs(here), tabs(there)])
expect("what is of no line has them, too", [t[0] for t in tabs(none)] == ["bytes", "values"], tabs(none))
text, spans = files(here, "2", "values")
expect("its second page: the rest of its nodes", text.startswith("Main.Node" + NL + "101 to 150 of 150, ") and '"no. 100"' in text and '"no. 99"' not in text, text[:300])
text, spans = files(here, "3", "values")
expect("its third: its leaves", text.startswith("Main.Leaf" + NL + "1 to 2 of 2, "), text[:200])
expect("and no fourth", files(here, "4", "values")[0] == "" and files(here, "0", "values")[0] == "", "")
expect("their bytes", files(there, "1", "bytes")[0].startswith("Main.Node" + NL + "1 to 100 of 250, "), files(there, "1", "bytes")[0][:200])
text, spans = files(there, "1", "values")
expect("only that line's", '"no. 150"' in text and '"no. 149"' not in text, text[:500])
expect("of no line: only those", '"no. 400"' in files(none, "1", "values")[0], files(none, "1", "values")[0][:400])
cell = next((x[4] for x in spans if len(x) > 4 and x[4].startswith("f0@")), "")
text, ways = files(there, "1", "values", "panel", cell)
expect("beside one: its fields, as by type", "fields" in text and "Node 150" in text and "held by" in text, text[:600])
ids = [x[6] for x in ways if len(x) > 6 and x[6].startswith("object/")]
expect("its ways know the line of what they lead to", ids and all(re.match(r"object/[0-9a-f]+\.[0-9a-f]+\.[0-9a-f]+(\.[0-9a-f]+)?/", i) for i in ids) and any(i.split("/")[1].count(".") == 3 for i in ids), ids)
own = next((i for i in ids if i.split("/")[1].split(".")[1] == format(0x5000 + 150, "x")), "")
holder = next((i for i in ids if i.split("/")[1].split(".")[1] == format(0x5000 + 74, "x")), "")
left = next((i for i in ids if i.split("/")[1].split(".")[1] == format(0x5000 + 301, "x")), "")
for one, box in ((own, there), (holder, here), (left, there)):
    s.look(sel=one)
    expect("one that is chosen stands in its line's box", one and s.nodes.get(one, ("",))[0] == box, [one, s.nodes.get(one), box])
text, ways = files(none, "1", "values")
cell = next((x[4] for x in ways if len(x) > 4 and x[4].startswith("f0@")), "")
one = next((x[6] for x in files(none, "1", "values", "panel", cell)[1] if len(x) > 6 and x[6].startswith("object/")), "")
s.look(sel=one)
expect("one of no line stands in that box", one and s.nodes.get(one, ("",))[0] == none, [one, s.nodes.get(one)])
s.end()

# it never can: by call site then, and why is said; asked for by name, the reason stands on the map
say(97)
s = Session("")
s.look()
expect("a runtime that never can: by call site", any(n.startswith("site-") for n in s.nodes) and "not read by type: shown **by call site**" in s.told, [list(s.nodes)[:5], s.told[:300]])
s.end()
s = Session("type")
s.look()
expect("asked for all the same: why not", "a Fake of this age is not read by type" in s.nodes["."][1] and len(s.nodes) == 1, s.nodes)
s.end()

# a big heap is read in parts, one at each look, and how far it is is said
say(96)
s = Session("type")
parts = []
for _ in range(5):
    s.look()
    parts.append(s.nodes["."][1])
    time.sleep(1.1)
expect("read in parts: how far it is", all(f"being read: {n} %" in t for n, t in zip([25, 50, 75], parts)) and "in memory" in parts[3], parts)
expect("and after it, the last answer stays while the next is made", "in memory" in parts[4], parts)
s.end()

# a program that hasn't collected yet isn't empty: its own types stand by what was just made
say(95)
s = Session("type")
s.look(scale="2")
expect("nothing outlived a collection: the program's own are there, and it is said", s.nodes.get("type/Main.Node") == ("own/Main", "Node  x2,003  63 KB") and "no collection yet" in s.labels.get("type/Main.Node", "") and "type/GHC.Types.:" not in s.nodes, (s.nodes, s.labels.get("type/Main.Node")))
time.sleep(1.1)
say(0)
s.look(scale="2")
expect("from the first that did on, it is by those", s.nodes.get("type/Main.Node", ("", ""))[1].startswith("Node  x40,000  1.2 MB") and "type/Main.Leaf" in s.nodes and "type/Shop.Till.Receipt" not in s.nodes and not [i for i, layer in s.a if layer == "growing"], s.nodes)
s.end()

# at the first look it can't say yet
say(99)
s = Session("type")
s.look()
expect("nothing said yet: that is said", list(s.nodes) == ["."] and "can't be read by type yet" in s.nodes["."][1], s.nodes)
say(0)
time.sleep(1.1)
s.look()
expect("until it does", "own/Main" in s.nodes, s.nodes)
s.end()
# a wrapper, which starts the program in its place later: by type is offered before there is a runtime, and comes with it
native, go = program, os.path.join(state, "go")
program = os.path.join(state, "wrapper")
open(program, "w").write(f"#!/bin/sh\nwhile ! [ -e {go} ]; do sleep 0.1; done\nexec {native}\n")
os.chmod(program, 0o755)
for grain in ["", "type", "site"]:
    s = Session(grain)
    expect(f"a wrapper, opened by {grain!r}: by type is offered", s.opened[3] == "type site address shape", s.opened)
    s.look()
    expect(f"a wrapper, {grain!r}: no types before there is a runtime", "own/Main" not in s.nodes, list(s.nodes)[:9])
    open(go, "w").close()
    until = time.time() + 8
    while grain != "site" and "own/Main" not in s.nodes and time.time() < until:
        time.sleep(0.3)
        s.look()
    if grain == "site":
        time.sleep(1.5)
        s.look()
        expect("a wrapper, by site as asked for: it stays so", "own/Main" not in s.nodes, list(s.nodes)[:9])
        expect("and leads to the types", s.ask("grain", "type") is not None and (s.look() or "own/Main" in s.nodes), list(s.nodes)[:9])
    else:
        expect(f"a wrapper, {grain!r}: its program by type", "own/Main" in s.nodes, list(s.nodes)[:9])
    s.end()
    os.remove(go)
# a runtime that is loaded when the program has long had memory, as the JVM's is
source = os.path.join(state, "late.c")
open(source, "w").write("int table_put(void) { return 1; }\n")
cc = os.environ.get("CC", "cc").split()
subprocess.run([*cc, "-shared", "-fPIC", "-o", state + "/late.so", source], check=True)
open(source, "w").write(f"""#include <dlfcn.h>
#include <stdlib.h>
#include <unistd.h>
char *kept[100];
int main(void) {{
    for (int i = 0; i < 100; i++)
        kept[i] = malloc(100);
    while (access("{go}", F_OK))
        usleep(50000);
    void *late = dlopen("{state}/late.so", RTLD_NOW);
    for (;;)
        sleep(late ? 1 : 2);
}}
""")
program = os.path.join(state, "late")
subprocess.run([*cc, "-o", program, source, "-ldl"], check=True)
for grain, stands in [("", ""), ("", "site-main"), ("type", ""), ("address", "")]:
    s = Session(grain)
    s.look(sel=stands)
    expect(f"a late runtime, {grain!r}: first without types", "own/Main" not in s.nodes and len(s.nodes) > 1, list(s.nodes)[:9])
    open(go, "w").close()
    told, until = s.told, time.time() + 4
    while "own/Main" not in s.nodes and time.time() < until:
        time.sleep(0.3)
        s.look(sel=stands)
        told += s.told
    if stands or grain == "address":
        expect(f"a late runtime, {grain!r} {stands!r}: the map stays under who looks at it", "own/Main" not in s.nodes, list(s.nodes)[:9])
    else:
        expect(f"a late runtime, {grain!r}: by type when it is there, and said so", "own/Main" in s.nodes and "shown **by type** now" in told, (list(s.nodes)[:9], told[-300:]))
    s.end()
    os.remove(go)
# a script that runs the program as its child: whose types they are is said
program = os.path.join(state, "parent")
open(program, "w").write(f"#!/bin/sh\n{native}\necho done\n")
os.chmod(program, 0o755)
s = Session("type")
s.look()
child = re.search(r"It runs toy \(pid (\d+)\) as its child", s.told)
expect("a script with a child: which to open", child, s.told[-400:])
s.end()
if child:
    subprocess.run(["kill", child[1]], stderr=subprocess.DEVNULL)
program = native
real, state = state, tempfile.mkdtemp()  # (no runtime is found there)
# where there is no runtime, debug info says the types
s = Session("type")
s.look()
expect("by type is offered of one with debug info", s.opened[3] == "type site address shape", s.opened)
expect("by type of a program with debug info", any(n.startswith("own/") for n in s.nodes) and "typeless" in s.nodes and "runtime" not in s.nodes, list(s.nodes)[:9])
s.end()
# asked for by type where nobody can say it: not an empty map, but by call site, and why
bare = os.path.join(state, "bare")
shutil.copy(native, bare)
subprocess.run(["strip", "-g", bare], check=True)
program = bare
s = Session("type")
s.look()
expect("by type of a program without a runtime or debug info is by call site, said so", any(n.startswith("site-") for n in s.nodes) and "by type needs a language's runtime" in s.told, (list(s.nodes)[:5], s.told[-300:]))
s.end()
shutil.rmtree(state)
shutil.rmtree(real)
print("; ".join(wrong)[:4000], end="")
sys.exit(1 if wrong else 0)
