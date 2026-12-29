#!/usr/bin/env python3
"""panel.py HEAPPOPOTAMUS TOYS CC DIR: the editor's panel (`files`, a line `ID K bytes panel KEY`) of toys/typed.c,
built in DIR: a struct's fields with their values and types, what a pointer leads to, the declaration and
the allocating line from the source; each kind of value written from it as it is typed and put back by its
undo, to the byte; what is not such a value refused. And that it says so when the source is newer or gone,
and when there is no debug info. Prints what was wrong; exits 1 if anything was."""
import os, re, shutil, struct, subprocess, sys, time

hp, toys, cc, folder = sys.argv[1:5]
T, NL = "\t", "\n"
wrong = []

def expect(what, true, shown=""):
    if not true:
        wrong.append(f"{what}: {shown!r}" if shown != "" else what)

def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)

def escape(s):
    return s.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")

def piece(line, span):
    """what a span is of its line: its place and length are in bytes"""
    return line.encode()[int(span[1]) - 1 : int(span[1]) - 1 + int(span[2])].decode()

class Program:
    def __init__(self, path, *argv):
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.ask("open", T.join([path, "address", *argv]))
        self.chunks = {}
        until = time.time() + 20
        while time.time() < until and len(self.chunks.get("fruit_new", [])) < 2:
            time.sleep(0.4)
            self.ask("refresh", NL + T.join(["0", "0", "30000", "30000", "20", "", "150"]))
            self.ask("refresh", "")
            index = self.ask("index-delta", "0")
            self.tabs = {l.split(T)[1]: l.split(T)[3] for l in index.split(NL) if l.startswith("a" + T) and T + "tabs" + T in l}
            self.chunks = {}
            for f in (l.split(T) for l in index.split(NL) if l.startswith("n" + T)):
                if f[3] == "chunk":
                    self.chunks.setdefault(f[7].split()[0], []).append(f[1])

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        head = self.p.stdout.readline().decode().rstrip(NL)
        return self.p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

    def text(self, *asked):
        """a `t` record's text, its spans, and what it says was asked"""
        f = self.ask("files", T.join(asked)).rstrip(NL).split(T)
        spans = [[unescape(x) for x in l.split(T)] for l in unescape(f[3]).split(NL) if l]
        return unescape(f[2]), spans, f[5:]

    def panel(self, chunk, key):
        return self.text(chunk, "1", "bytes", "panel", key)

    def bytes(self, chunk):
        """a chunk's bytes, from its page"""
        rows = [l[7:55] for l in self.text(chunk, "1", "bytes")[0].split(NL) if re.match(r"\+[0-9a-f]{4}  ", l)]
        return bytes.fromhex("".join(rows).replace(" ", ""))

    def fields(self, chunk, key):
        """the panel's part `fields`: each row by its path (`at.column`, `names[1]`): its line's number and the line"""
        lines, rows, above = self.panel(chunk, key)[0].split(NL), {}, []
        if "fields" not in lines:
            return rows
        for n in range(lines.index("fields") + 1, len(lines)):
            if not lines[n]:
                break
            name = re.match(r"( +)(.+?)  ", lines[n])
            if name and len(name[1]) % 2 == 0:
                above = above[: len(name[1]) // 2 - 1] + [name[2]]
                rows[above[0] + "".join(a if a[0] == "[" else "." + a for a in above[1:])] = (n + 1, lines[n])
        return rows

    def cell(self, chunk, key, field):
        """what the panel shows of a field, and the id it is written by"""
        n, line = self.fields(chunk, key).get(field, (0, None))
        for x in self.panel(chunk, key)[1] if line else []:
            if int(x[0]) == n and len(x) > 7 and x[7]:
                return piece(line, x), x[7]
        return line, None

    def write(self, edit, text):
        f = [unescape(x) for x in self.ask("edit", T.join(["write", escape(edit), "", escape(text)])).split(T)]
        return f[0] == "1", f[1].split(T), f[2]

    def end(self):
        self.p.stdin.close()
        self.p.wait(10)

source = os.path.join(folder, "typed.c")
shutil.copy(os.path.join(toys, "typed.c"), source)
os.utime(source, (1e9, 1e9))
lines = open(source).read().split(NL)
line_of = lambda words: next(i for i, l in enumerate(lines, 1) if words in l)
built = os.path.join(folder, "typed")
plain = os.path.join(folder, "typed-plain")
flags = ["-std=gnu11", "-O1", "-fno-omit-frame-pointer"]
subprocess.run([*cc.split(), *flags, "-g", source, "-o", built], check=True)
subprocess.run([*cc.split(), *flags, source, "-o", plain], check=True)

t = Program(built)
pears = [c for c in t.chunks.get("fruit_new", []) if t.bytes(c).startswith(b"pear")]
if not pears:
    print("no chunk typed as a Fruit:", t.chunks, end="")
    t.end()
    sys.exit(1)
pear = pears[0]
expect("the tab, its pages and its panel", unescape(t.tabs[pear]) == "bytes\t1\t\tpanel tint parts aside\nhalt when\t1\t\ttint", t.tabs[pear])

# what it says
text, spans, asked = t.panel(pear, "fc")
expect("what was asked for comes back", asked == ["1", "bytes", "panel", "fc"], asked)
for says in [
    r"^Fruit$", r"^name +offset +size +type +value$", r'^  name +0x00 +12 +char\[12\] +"pear"$', r"^  count +0x0c +4 +int +-3$", r"^  weight +0x10 +8 +double +0\.1$",
    r"^  price +0x18 +4 +float +2\.5$", r"^  state +0x1c +4 +State +RIPE$", r"^  sold +0x20 +1 +(_Bool|bool) +true$", r"^  sweet +unsigned int +\(bit field\)$",
    r"^  at +0x22 +4 +Place +\{ 0, 9 \}$", r"^    row +0x22 +2 +short.* 0$", r"^    column +0x24 +2 +short.* 9$", r'^  note +0x28 +8 +char \* +0x[0-9a-f]+  "from the garden"$',
    r'^  next +0x30 +8 +struct Fruit \* +0x[0-9a-f]+  "apple", -3, 0\.1, \.\.\.$', r'^    name +0x00 +12 +char\[12\] +"apple"$',
    r"^  either +0x38 +8 +union +one of these$", r"^    number +0x38 +8 +long.* 77$", r"^    real +0x38 +8 +double ",
    r"^  size +0x40 +4 +Size +UNKNOWN$", r"^  seeds +0x44 +1 +unsigned char +200$", r"^  ripeness +0x45 +1 +signed char +-56$",
    rf"^declared  typed\.c:{line_of('typedef struct Fruit')}$", r"^      int count;$", r"^  } Fruit;$",
    rf"^  typed\.c:{line_of('*f = calloc')}, in fruit_new$", r"^  Fruit \*f = calloc\(1, sizeof \*f\);$",
    rf"^  called from typed\.c:{line_of('fruit_new(' + chr(34) + 'pear')}, in main$",
]:
    expect(f"the panel does not say {says}", re.search(says, text, re.M), text if not wrong else "")
expect("the source is not newer, and is said to be", "newer" not in text)
notes = [x[5] for x in t.text(pear, "1", "bytes")[1] if len(x) > 5]
expect("the page's own words: with a sign only what has one", any(n.endswith("seeds = 200") for n in notes) and any(n.endswith("ripeness = -56") for n in notes) and any("size = UNKNOWN" in n for n in notes), notes[-4:])
# its parts: each a heading alone on its line, and no other heading but the names of a table's columns
heads = [(text.split(NL)[int(x[0]) - 1], x) for x in spans if x[3] == "6"]
expect("the panel's parts, in their order", [h for h, _ in heads if "  " not in h] == ["fields", "read as", "source", "pointers"], heads)
expect("a table's names are one heading from end to end", all(x[1] == "1" and int(x[2]) == len(h.encode()) for h, x in heads), heads)
marked = [text.split(NL)[int(x[0]) - 1] for x in spans if x[3] == "4"]
expect("marked: the declaration of the cursor's field", [m.split()[:2] for m in marked] == [["int", "count;"]], marked)
links = [x for x in spans if len(x) > 6 and x[6]]
expect("a link opens the tab of bytes", links and all(x[9:11] == ["bytes", "1"] for x in links if x[6].startswith("0x")), links[:2])

# a newer lopan says after the key which of its cells the cursor is on (and may say more one day): the same panel
for box, key in [(pear, "fc"), ("heap", "fc@" + pear[2:]), (pear, ""), ("heap", "")]:
    asked_so_far = t.text(box, "1", "bytes", "panel", key)[0]
    for more in [["0"], ["1"], [""], ["1", "something", "new"]]:
        said, _, back = t.text(box, "1", "bytes", "panel", key, *more)
        expect(f"{box}: asked with {more} after the key", asked_so_far and said == asked_so_far and back == ["1", "bytes", "panel", key, *more], [said[:80], back])

# a field's name and value have the key of its bytes on the page beside the panel: pointed at, each shows the other
for box, tab in [(pear, "bytes"), ("heap", "bytes"), ("heap", "values")]:
    tail = "" if box == pear else "@" + pear[2:]
    on_page = {x[4] for x in t.text(box, "1", tab)[1] if len(x) > 4 and x[4]}
    text, spans, _ = t.text(box, "1", tab, "panel", "fc" + tail)
    rows = text.split(NL)
    keyed = {}
    for x in spans:
        if len(x) > 4 and x[4]:
            keyed.setdefault(x[4], []).append(piece(rows[int(x[0]) - 1], x))
    for off, words in [("0", ["name", '"pear"']), ("c", ["count", "-3"]), ("1c", ["state", "RIPE"])]:
        expect(f"{box}, {tab}: the field at {off}", keyed.get(f"f{off}{tail}") == words and f"f{off}{tail}" in on_page, keyed.get(f"f{off}{tail}"))
    # (what a pointer leads to has the keys of its own chunk, which is on another page than a chunk's)
    own = {k for k in keyed if box != pear or "@" not in k}
    expect(f"{box}, {tab}: no key that the page has not", own <= on_page, own - on_page)

# over the bytes, which of the 16 is where; it begins as a heading, so that lopan keeps it in sight
for box in (pear, "heap"):
    text, spans, _ = t.text(box, "1", "bytes")
    lines_of = text.split(NL)
    at = next(i for i, l in enumerate(lines_of) if l.startswith("       00 01 02"))
    ruler, row = lines_of[at], next(l for l in lines_of[at:] if l.startswith("+0000"))
    expect(f"{box}: the bytes' numbers", ruler == "       00 01 02 03 04 05 06 07  08 09 0a 0b 0c 0d 0e 0f  0123456789abcdef" and [x[1:4] for x in spans if x[0] == str(at + 1)] == [["1", "7", "6"], ["8", str(len(ruler) - 7), "1"]], ruler)
    expect(f"{box}: they stand over the bytes and letters", len(ruler) == len(row) and all((a == " ") == (b == " ") for a, b in zip(ruler[7:55], row[7:55])), [ruler, row])
    # the chunks' titles begin with a heading, too, but aren't all of one: by that lopan puts them beside the bytes, and
    # keeps the numbers in sight, not them
    titles = [(lines_of[int(x[0]) - 1], x) for x in spans if x[3] == "6" and x[1] == "1" and x[0] != str(at + 1)]
    expect(f"{box}: no other heading takes their place", all(int(x[2]) < len(l.encode()) for l, x in titles) and bool(titles) == (box == "heap"), titles[:3])
# a pointer's bytes are bytes: written, and told apart, but no link; that is the panel's
text, spans, _ = t.text(pear, "1", "bytes")
bytes_of = lambda key: [x for x in spans if len(x) > 4 and x[4] == key]
note_at = next(k for k in {x[4] for x in spans if len(x) > 5} if any("Fruit.note" in x[5] for x in bytes_of(k) if len(x) > 5))
expect("a pointer's bytes and letters in the colour of a pointer", len(bytes_of(note_at)) == 16 and all(x[3] == "5" for x in bytes_of(note_at)), bytes_of(note_at)[:3])
expect("and no link among them, but an id to write", not [x for x in spans if len(x) > 6 and x[6]] and bytes_of(note_at)[0][7], [x for x in spans if len(x) > 6 and x[6]][:2])
expect("other bytes are not", all(x[3] != "5" for x in bytes_of("f0") + bytes_of("fc")))
_, spans, _ = t.panel(pear, note_at)
expect("the panel leads there", [x for x in spans if len(x) > 6 and x[6] == t.chunks["note_new"][0] and x[4] == note_at], spans[:9])

# which element of an array the cursor is in
text, _, _ = t.panel(t.chunks["rows_new"][0], "f38")
expect("the fourth row of ten", "4 of 10 in this chunk" in text and re.search(r"^  id +0x30 +8 +long.* 103$", text, re.M) and re.search(r"^  value +0x38 +8 +long.* 0$", text, re.M), text)

# letters alone are a text, and are written as one; where no type is declared, none is said to be
note = t.chunks["note_new"][0]
text, _, _ = t.panel(note, "+3")
expect("a chunk of letters is one text", re.search(r'^  \(it\) +0x00 +16 +char\[16\] +"from the garden"$', text, re.M) and " of 16 in this chunk" not in text and "declared" not in text, text)
letters = t.bytes(note)
done, undo, message = t.write(t.cell(note, "f0", "(it)")[1], "of the garden's")
expect("written as one", done and t.bytes(note) == b"of the garden's\0", message)
t.write(undo[1], undo[3])
expect("and put back", t.bytes(note) == letters)

# each kind of value, written as it is typed, and put back
was = t.bytes(pear)
for field, typed, shown, at, now in [
    ("count", "12", "12", 12, struct.pack("<i", 12)),
    ("weight", "600", "600.0", 16, struct.pack("<d", 600)),
    ("price", "3", "3.0", 24, struct.pack("<f", 3)),
    ("price", "-1e3", "-1000.0", 24, struct.pack("<f", -1000)),
    ("state", "ROTTEN", "ROTTEN", 28, struct.pack("<i", 7)),
    ("state", "0", "RAW", 28, struct.pack("<i", 0)),
    ("sold", "false", "false", 32, b"\0"),
    ("size", "BIG", "BIG", None, None),
    ("size", "-1", "UNKNOWN", None, None),
    ("seeds", "255", "255", None, None),
    ("ripeness", "-1", "-1", None, None),
    ("name", "plum", '"plum"', 0, b"plum".ljust(12, b"\0")),
    ("name", '"a fig"', '"a fig"', 0, b"a fig".ljust(12, b"\0")),
    ("name", "elevenchars", '"elevenchars"', 0, b"elevenchars\0"),
    ("at.column", "-2", "-2", None, None),
]:
    before, edit = t.cell(pear, "f0", field)
    done, undo, message = t.write(edit, typed) if edit else (False, [], "no id to write it by")
    after = t.cell(pear, "f0", field)[0]
    expect(f"{field} = {typed}", done and after == shown, [done, message, after])
    if at is not None:
        expect(f"{field} = {typed}: only its own bytes, and these", t.bytes(pear) == was[:at] + now + was[at + len(now) :], t.bytes(pear))
    if done:
        redone, redo, message = t.write(undo[1], undo[3])
        expect(f"{field}: its undo", redone and t.bytes(pear) == was, message)
        again, undo, message = t.write(redo[1], redo[3])
        expect(f"{field}: written again by the undo's undo", again and t.cell(pear, "f0", field)[0] == shown, message)
        t.write(undo[1], undo[3])
        expect(f"{field}: and put back", t.bytes(pear) == was)

# more pointers at the cursor than are followed: only so many are, and what comes after them is there whole
text, _, _ = t.panel(t.chunks["crowd_new"][0], "f0")
expect("many pointers at one place", re.search(r"^  last +0x188 +8 +long( int)? +4711$", text, re.M), text)

# seldom ones: texts in an array are each their own; what is behind a text's 0 stays; letters that are not ASCII
o = t.chunks["odd_new"][0]
text, _, _ = t.panel(o, "f0")
for says in [r"^  names +0x00 +18 +char\[3\]\[6\] +3 of them$", r'^    \[0\] +0x00 +6 +char\[6\] +"ann"$', r'^    \[1\] +0x06 +6 +char\[6\] +"bob"$', r'^    \[2\] +0x0c +6 +char\[6\] +"cyd"$',
             r"^  grid +0x14 +24 +int\[2\]\[3\] +6 of them$", r"^    \[1\]\[2\] +0x28 +4 +int +12$", r'^  spare +0x2c +8 +char\[8\] +"abc"$',
             r'^  accent +0x34 +10 +char\[10\] +"été"$', r"^  wide +0x80 +16 +long double +not read: 16 bytes wide$", r"^  many +0x90 +4 +Many +Nbbbbbbbbbb1$"]:
    expect(f"the panel does not say {says}", re.search(says, text, re.M), text)
was_odd = t.bytes(o)
for field, typed, at, now in [("names[0]", "zed", 0, b"zed\0"), ("names[1]", "x", 6, b"x\0b\0"), ("grid[1][2]", "-1", 38, None), ("spare", "z", None, None),
                              ("accent", "déjà", None, None), ("many", "12", None, None)]:
    edit = t.cell(o, "f0", field)[1]
    done, undo, message = t.write(edit, typed) if edit else (False, [], "no id")
    expect(f"{field} = {typed}", done and typed.strip() in (t.cell(o, "f0", field)[0] or "") or (field == "many" and done), message)
    b = t.bytes(o)
    if now:
        expect(f"{field} = {typed}: its own bytes alone", b == was_odd[:at] + now + was_odd[at + len(now):], b[:24])
    if field == "spare":
        expect("what is behind a text's 0 stays", b"z\0c\0de\0\0" in b, b[40:60])
    if done:
        t.write(undo[1], undo[3])
    expect(f"{field}: put back", t.bytes(o) == was_odd)
done, _, message = t.write(t.cell(o, "f0", "many")[1], "Nbbbbbbbbbb2")
expect("names too many for an id: it says a number", not done and message.startswith("a number"), message)
for c in (o, pear):
    for x in t.panel(c, "f0")[1]:
        expect("an id lopan takes", len(x) < 8 or len(x[7]) < 1024, len(x[7]) if len(x) > 7 else 0)
# a text cut to its column has no id: what is typed is meant for all of it
cut = [x for x in t.text("heap", "1", "values")[1] if len(x) > 4 and x[4].endswith("@" + o[2:]) and "a title that" in x[5]]
expect("a cut text is not to be written, but in the panel", cut and all(len(x) < 8 or not x[7] for x in cut) and t.cell(o, "f0", "title")[1], cut)
# a struct of thousands: its array in parts
b = t.chunks["big_new"][0]
text, _, _ = t.panel(b, f"f{64 + 8 * 2000:x}")
shown = re.findall(r"^      \[(\d+)\] +0x[0-9a-f]+ +8 +(?:struct )?Row \*", text, re.M)
rows = t.fields(b, f"f{64 + 8 * 2000:x}")
expect("of a long array the part the cursor is in, and the others closed", "slot[2000 to 2099][2000]" in rows and "slot" in rows and shown == [str(k) for k in range(2000, 2100)] and len(re.findall(r"^    \[\d+ to \d+\] ", text, re.M)) > 30 and "fields before" not in text and "more fields after" not in text, [shown[:2], len(shown), text[:300]])
values = t.text("heap", "1", "values")[0]
expect("the table has the first of them", "Big, 1 row; its first fields" in values and "slot[22]" in values and "slot[23]" not in values)

# what is no such value is refused, and nothing is written
for field, typed, why in [
    ("count", "3000000000000", "fits"), ("count", "1.5", "whole"), ("weight", "heavy", "a number"), ("weight", "", ""), ("price", "1e300", "fits"), ("state", "SOUR", "RAW, RIPE, ROTTEN"), ("state", "1.5", "a whole number"),
    ("sold", "maybe", "false or true"), ("sold", "2", "false or true"), ("name", "twelve chars", "too long"), ("name", "x" * 5000, "too long"),
]:
    edit = t.cell(pear, "f0", field)[1]
    done, _, message = t.write(edit, typed)
    expect(f"{field} = {typed[:20]!r} is refused", not done and why in message, message)
edit = t.cell(pear, "f0", "name")[1]
_, back_to_pear, _ = t.write(t.cell(pear, "f0", "name")[1], "quince")
done, _, message = t.write(edit, "plum")
expect("a text changed since is not written over", not done and "changed" in message, message)
t.write(back_to_pear[1], back_to_pear[3])
for broken in ["t", "t1", edit[:20], edit.replace("t", "q", 1), edit.split(".")[0] + "." + "00" * 300, "e" + edit[1:]]:
    expect(f"a broken id: {broken[:30]}", not t.write(broken, "1")[0])
# what is asked wrongly has no text, and is answered
for asked in [("1", "bytes", "panel", "fffffffffffffffff"), ("1", "bytes", "panel", "f9999"), ("2", "bytes", "panel", ""), ("0", "bytes"), ("1", "nothing")]:
    text, _, back = t.text(pear, *asked)
    expect(f"asked for {asked}", text == "" and back == list(asked), [text[:60], back])

# a block and a region open too: their chunks' bytes one after another, each named, each cell as in its own page
boxes = [i for i in t.tabs if i == "heap" or i.startswith("heap/")]
expect("the heap's region and its block have the tab", len(boxes) == 2, boxes)
for box in boxes:
    pages = int(unescape(t.tabs[box]).split(T)[1])
    seen, cells = {}, {}
    for k in range(1, pages + 1):
        text, spans, back = t.text(box, str(k), "bytes")
        expect(f"{box}: page {k} of {pages}", text and back == [str(k), "bytes"], back)
        now = None
        for line in text.split(NL):
            head = re.match(r"([^\s+].*?)  (0x[0-9a-f]+)  [0-9]+ [KM]?B", line)
            if head:
                now = head[2]
                seen.setdefault(now, [head[1], b""])
            row = re.match(r"\+([0-9a-f]{4})  (.{48})", line)
            if row:
                seen[now][1] += bytes.fromhex(row[2].replace(" ", ""))
        for x in spans:
            if len(x) > 7 and x[7]:
                cells.setdefault(x[4], x[7])
        more = t.text(box, str(k), "bytes", "panel", "")[0]
        expect(f"{box}: page {k} has a panel with no cell under the cursor", more)
    expect(f"{box}: no page after the last", not t.text(box, str(pages + 1), "bytes")[0])
    ours = [c for name in ("fruit_new", "note_new", "rows_new") for c in t.chunks[name]]
    expect(f"{box}: all its chunks, by address", set(ours) <= set(seen) and list(seen) == sorted(seen, key=lambda a: int(a, 16)), seen.keys())
    expect(f"{box}: named by their types", seen.get(pear, [""])[0] == "Fruit" and seen.get(t.chunks["rows_new"][0], [""])[0].startswith("Row"), [v[0] for v in seen.values()])
    expect(f"{box}: the bytes are the chunk's", seen.get(pear, ["", b""])[1] == t.bytes(pear))
    key = "f10@" + pear[2:]
    here, _, back = t.text(box, "1", "bytes", "panel", key)
    way = f"its own box: {pear}\n"  # (beside a page of several chunks alone, where there is one)
    expect(f"{box}: the panel is the chunk's own", here and here.replace(way, "") == t.panel(pear, "f10")[0] and back[3] == key, here[:200])
    expect(f"{box}: and has the way to its box", way in here, here[:200])
    done, undo, message = t.write(cells[key], "7") if key in cells else (False, [], "no cell")
    expect(f"{box}: a value written there", done and t.bytes(pear) == was[:16] + struct.pack("<d", 7) + was[24:], message)
    if done:
        t.write(undo[1], undo[3])
    for key in ["f10", "f10@", "f10@1", "@", "f99999@" + pear[2:]]:
        expect(f"{box}: a cell that is none ({key})", not t.text(box, "1", "bytes", "panel", key)[0])

# and a tab of values: a table for each type, a row for each chunk (an array's: for each element)
for box in boxes:
    named = [l.split(T)[0] for l in unescape(t.tabs[box]).split(NL)]
    expect(f"{box}: its tabs", named == ["bytes", "values"], named)
    text, spans, _ = t.text(box, "1", "values")
    lines = text.split(NL)
    row = lambda words: next((l for l in lines if l.startswith(words)), "")
    names = next((l for l in lines if re.match("chunk +name ", l)), "")
    expect(f"{box}: the names of the columns", re.match(r"chunk +name +count +weight +price +state +sold +sweet +at\.row +at\.column +note +next +either\.number +size +seeds +ripeness$", names), names)
    expect(f"{box}: a chunk's row", re.match(rf'{pear}  "pear" +-3 +0\.1 +2\.5 +RIPE +true +\(bit field\) +0 +9 +0x[0-9a-f]+ +0x[0-9a-f]+ +77 +UNKNOWN +200 +-56$', row(pear)), row(pear))
    starts = lambda l: [m.start() for m in re.finditer(r"(?<=  )\S", l)]
    expect(f"{box}: every value under its name", names and starts(names) == starts(row(pear)), [names, row(pear)])
    # the pear is known by a global (`Fruit *`), the apple by the pear (`struct Fruit *`): one type all the same
    fruit = [l for l in lines if re.match(r'0x[0-9a-f]+  "(pear|apple)"', l)]
    expect(f"{box}: a type of two names has one table", len(fruit) == 2 and len([l for l in lines if re.match("chunk +name ", l)]) == 1, lines)
    one = t.chunks["rows_new"][0]
    elements = [l for l in lines if l.startswith(one + "[")]
    expect(f"{box}: an array's elements", [re.split(" +", l) for l in elements] == [[f"{one}[{i}]", str(100 + i), "0"] for i in range(10)], elements)
    expect(f"{box}: a chunk of letters is one text", re.search(r'  "from the garden"$', row(t.chunks["note_new"][0])), row(t.chunks["note_new"][0]))
    cell = {x[4]: x for x in spans if len(x) > 7 and x[7]}
    key = "f38@" + one[2:]
    expect(f"{box}: a cell's panel is its own element's", "4 of 10 in this chunk" in t.text(box, "1", "values", "panel", key)[0])
    done, undo, message = t.write(cell[key][7], "-9") if key in cell else (False, [], "no cell")
    expect(f"{box}: a value written in the table", done and re.search(r"\[3\] +103 +-9$", t.text(box, "1", "values")[0], re.M), message)
    if done:
        t.write(undo[1], undo[3])
    expect(f"{box}: no cell of the table is a link, a click chooses", not [x for x in spans if len(x) > 6 and x[6]], [x for x in spans if len(x) > 6 and x[6]][:3])
    head = [x[4] for x in spans if len(x) > 5 and x[3] == "6" and x[5] == "float"]
    told = t.text(box, "1", "values", "panel", head[0])[0] if head else ""
    expect(f"{box}: beside a column's head, what it is", re.match(r"price  a field of (struct )?Fruit: float, 4 bytes at 0x18\n", told) and "source\n" in told and "read as" not in told, told[:300] or head)
    expect(f"{box}: a panel with no cell under the cursor", t.text(box, "1", "values", "panel", "")[0])
    for k in ["0", "2", "99999999999999999999"]:
        expect(f"{box}: no page {k} of values", not t.text(box, k, "values")[0] and not t.text(box, k, "values", "panel", "")[0])
expect("a chunk has no tab of values", not t.text(pear, "1", "values")[0])

# the source changed since, then gone
os.utime(source)
os.utime(built, (1.1e9, 1.1e9))
expect("a newer source is told", "newer than the program" in t.panel(pear, "f0")[0])
os.remove(source)
text = t.panel(pear, "f0")[0]
expect("a source that is gone is told, its line still said", "not on this machine" in text and "declared  typed.c:" in text, text)
# a program names its sources itself: another file of the user's is not shown for it
os.mkdir(os.path.join(folder, "other"))
open(os.path.join(folder, "other", "notes.txt"), "w").write("my own words\n" * 200)
os.symlink(os.path.join(folder, "other", "notes.txt"), source)
text = t.panel(pear, "f0")[0]
expect("a file that is no source is not shown", "my own words" not in text and "not a source file" in text, text)
os.remove(source)
os.mkfifo(source)
expect("a pipe in its place is not read", "not a source file" in t.panel(pear, "f0")[0])
os.remove(source)
t.end()

# by call site, 250 small chunks: one page of bytes, three of values, each row once, each with its panel
t = Program(built, "small")
t.ask("grain", "site")
for _ in range(10):
    t.ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.1", "", "150"]))
    index = t.ask("index-delta", "0")
    tabs = [unescape(l.split(T)[3]) for l in index.split(NL) if l.startswith("a" + T + "site-small_new" + T + "tabs" + T)]
    if tabs:
        break
    time.sleep(0.3)
expect("the small ones' tabs", tabs == ["bytes\t1\t\tpanel tint parts aside\nvalues\t3\t\tpanel tint parts\nhalt when\t1\t\ttint"], tabs)
told = []
for k in ["1", "2", "3"]:
    rows = re.findall(r"^0x([0-9a-f]+) ", t.text("site-small_new", k, "values")[0], re.M)
    told += rows
    whole = t.text("site-small_new", k, "values", "panel", "")[0]
    last = t.text("site-small_new", k, "values", "panel", "+0@" + rows[-1])[0] if rows else ""
    expect(f"page {k} of values has its panels", "in small_new" in whole and "in small_new" in last, [whole[:60], last[:60]])
expect("each small one once, by address", len(told) == 250 and told == sorted(set(told), key=lambda a: int(a, 16)), len(told))
expect("no fourth page, and no second of bytes", not t.text("site-small_new", "4", "values", "panel", "")[0] and not t.text("site-small_new", "2", "bytes", "panel", "")[0])
t.end()

# without debug info
t = Program(plain)
pear = [c for c in t.chunks.get("fruit_new", []) if t.bytes(c).startswith(b"pear")]
if not pear:
    wrong.append("without debug info: no chunk of fruit_new")
else:
    text, spans, _ = t.panel(pear[0], "+c")
    for says in [r"^type +value +in hex +from$", r"^int8 +-3 +0xfd +\+0xc$", r"^uint8 +253 +0xfd +\+0xc$", r"^int32 +-3 +0xfffffffd +\+0xc$", r"^  in fruit_new$", r"^  its line is not known: no debug info there", r"^  called from main$"]:
        expect(f"without debug info the panel does not say {says}", re.search(says, text, re.M), text)
    was = t.bytes(pear[0])
    expect("the panel opens on what the bytes may be", text.startswith("fruit_new  of what type is not known" + NL + "read as" + NL) and (NL + "fields") not in text, text[:60])
    # a click into the middle of a number: it is read from its beginning, too, and that comes first
    for key in ["+10", "+13", "+16"]:
        text, spans, _ = t.panel(pear[0], key)
        first = text.split(NL)[3]
        expect(f"{key}: the double it is in is the likeliest", re.match(r"double +0\.1 +0x3fb999999999999a +\+0x10$", first), text[:300])
    edit = [x[7] for x in spans if x[0] == "4" and len(x) > 7][0]
    done, undo, message = t.write(edit, "2")
    expect("read as a double, 2 is 2.0", done and t.bytes(pear[0])[16:24] == struct.pack("<d", 2), message)
    t.write(undo[1], undo[3])
    expect("and put back", t.bytes(pear[0]) == was)
    # letters, a pointer, and what can't be: said only where it may well be so
    text = t.panel(pear[0], "+0")[0]
    expect("letters are likeliest a text", re.search(r'read as\ntype .*\ntext +"pear" ', text) and not re.search("^(double|time|pointer) ", text, re.M), text[:300])
    text = t.panel(pear[0], "+30")[0]
    expect("a pointer comes first, with where it leads", re.search(r"read as\ntype .*\npointer +0x[0-9a-f]+ +- +\+0x30  pointer to 0x[0-9a-f]+ \(72 B, fruit_new\)", text), text[:300])
    # at the very end only what is left is read
    text, _, _ = t.panel(pear[0], f"+{len(was) - 1:x}")
    alone = re.findall(rf"^(\S+) .*\+0x{len(was) - 1:x}$", text, re.M)
    expect("the last byte is read as 8 bits alone", alone and set(alone) <= {"int8", "uint8", "letter"}, alone)
t.end()
print("; ".join(wrong)[:3000], end="")
sys.exit(1 if wrong else 0)
