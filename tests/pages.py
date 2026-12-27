#!/usr/bin/env python3
"""pages.py HEAPPOPOTAMUS PROGRAM: the toy's big buffer, opened, has `pages` (lopan's pager), and its
pages are its bytes: the first starts with its text, the last is its end, one past it is refused; a
mapping's pages are its bytes too, and rows like the one above are folded; each byte is a cell (`c`),
its hex digits and its character under one key.
Prints what was wrong; exits 1 if anything was."""
import re, subprocess, sys, time

hp, program = sys.argv[1], sys.argv[2]
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
T, NL = "\t", "\n"

def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip(NL)
    return head.split(T)[0], p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)

argv = program.split()  # the program, then its arguments: each a field after the (empty) grain
ask("open", T.join([argv[0], "address"] + argv[1:]))
time.sleep(1.5)
ask("refresh", "\n" + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
_, index = ask("index-delta", "0")
for _ in range(6):  # into the big buffer's group, following it as the map settles
    boxes = {l.split(T)[1]: l.split(T) for l in index.split(NL) if l.startswith("b" + T)}
    x, y, w, h = map(float, boxes["mmapped"][2:6])
    ask("refresh", "\n" + T.join([str(x), str(y), str(x + w), str(y + h), "20", "", "150"]))
    time.sleep(0.3)
    _, index = ask("index-delta", "0")
wrong = []
# (the region's box may be much wider than its one chunk, and chunks of the heap near it are shown too:
# the big buffer is the one that is in it)
inside = {l.split(T)[1] for l in index.split(NL) if l.startswith("n" + T) and l.split(T)[2].startswith("mmapped")}
# (its block has pages, too: of the one chunk in it, as many)
pages = [l.split(T) for l in index.split(NL) if T + "pages" + T in l and l.split(T)[1] in inside and l.split(T)[1].startswith("0x")]
if [f[3] for f in pages] != ["512"]:
    wrong.append(f"pages: {pages}")
else:
    big = pages[0][1]

    def page(i, k):
        """page k of node i, asked through `files`: its text, its spans (each a list of fields), and the record"""
        st, t = ask("files", i + T + str(k))
        f = t.rstrip(NL).split(T)
        if st != "ok" or t.count(NL) != 1 or len(f) != 6 or f[0] != "t" or f[1] != i or f[5] != str(k):
            return "", [], t  # one record, nothing after it, its page said last
        spans = [[unescape(x) for x in l.split(T)] for l in unescape(f[3]).split(NL) if l]
        return unescape(f[2]), spans, t

    text, spans, t = page(big, 1)
    # its second line says what the map cannot know of it (who points to it, off screen); then its bytes
    if not text.split(NL)[1:2] or not text.split(NL)[1].startswith("What points to it: only looked for"):
        wrong.append(f"page 1 does not say that what points to it is only looked for on screen: {t[:260]!r}")
    if not text.split(NL)[2:3] or "a big buffer" not in text.split(NL)[2]:
        wrong.append(f"page 1: {t[:200]!r}")
    # spans: by line, then column, a wider one before those it covers
    places = [(int(x[0]), int(x[1]), -int(x[2])) for x in spans]
    if places != sorted(places):
        wrong.append("spans not in order")
    # cells: each byte's two hex digits and its character, one key, at their columns
    lines = text.split(NL)
    cells = {}
    for x in spans:
        if len(x) > 4 and x[4]:
            ln, col, n = int(x[0]), int(x[1]), int(x[2])
            cells.setdefault(x[4], []).append(lines[ln - 1][col - 1 : col - 1 + n] if ln <= len(lines) else "")
    # (a field's bytes share one key: tests/fields.py checks those)
    odd = [(k, v) for k, v in cells.items() if k.startswith("+") and (len(v) != 2 or not (v[1] == "." or chr(int(v[0], 16)) == v[1]))]
    # its bytes' own keys (16 a row shown; folded rows have none), or a field's (typed by its debug info)
    plain = [k for k in cells if k.startswith("+")]
    if not cells or (plain and len(plain) % 16) or odd:
        wrong.append(f"cells: {len(cells)} keys, {odd[:3]}")
    text, spans, t = page(big, 512)
    if "+1ff000" not in text:
        wrong.append(f"page 512: {t[:200]!r}")
    text, spans, t = page(big, 513)
    if text or spans or not t.startswith("t" + T + big + T):
        wrong.append(f"page 513 given: {t[:100]!r}")
    # a mapping without chunks has pages too: the program's own starts with its ELF header
    first = sorted(l.split(T)[1] for l in index.split(NL) if T + "pages" + T in l and l.split(T)[1].startswith("map-"))
    text, spans, t = page(first[0], 1) if first else ("", [], "no mapping has pages")
    if "7f 45 4c 46" not in text:
        wrong.append(f"mapping page: {t[:200]!r}")
    # rows like the one before are folded: the big buffer's B's are one line, not 256
    text, spans, t = page(big, 2)
    if text.count(NL) > 4:
        wrong.append("page 2 not folded")
    # a node's own text and a page asked together: a record each, in the order asked, the page's with its K
    st, t = ask("files", big + NL + big + T + "2")
    recs = [r.split(T) for r in t.rstrip(NL).split(NL)]
    if st != "ok" or [len(r) for r in recs] != [5, 6] or recs[1][5] != "2":
        wrong.append(f"files with a page: {[len(r) for r in recs]}")
    # links: a pointer to a chunk is one span over its 8 bytes (23 columns) that says where it leads, a node
    # on the map (the chunk, or its bucket while that is a summary); its bytes' cells are under it
    ask("refresh", "\n" + T.join(["0", "0", "3000", "3000", "3", "", "150"]))  # the main heap, close enough to open
    time.sleep(0.5)
    ask("refresh", "")
    _, now = ask("index-delta", "0")
    ids = {l.split(T)[1] for l in now.split(NL) if l.startswith("n" + T)}
    small = [l.split(T)[1] for l in now.split(NL) if l.startswith("a" + T) and l.split(T)[2] == "pages" and l.split(T)[1] != big]
    links = []
    for i in small[:200]:
        text, spans, t = page(i, 1)
        links += [x for x in spans if len(x) > 6 and x[6]]
        if len(links) > 20:
            break
    over = [x for x in links if x[2] == "23"]
    if not over or [x for x in links if x[6] not in ids]:
        wrong.append(f"links: {len(links)} spans with a destination, {len(over)} over a pointer, off the map: {[x[6] for x in links if x[6] not in ids][:3]}")
    # `page` is gone
    st, t = ask("page", big + T + "1")
    if st != "no":
        wrong.append("page still answered")
print("; ".join(wrong), end="")
p.stdin.close()
sys.exit(1 if wrong else 0)
