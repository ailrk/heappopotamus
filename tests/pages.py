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

ask("open", program + T)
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
pages = [l.split(T) for l in index.split(NL) if T + "pages" + T in l and l.split(T)[1].startswith("0x")]
if [f[3] for f in pages] != ["512"]:
    wrong.append(f"pages: {pages}")
else:
    big = pages[0][1]
    st, t = ask("page", big + T + "1")
    text = unescape(t.split(T)[2]) if st == "ok" else t
    if not text.split(NL)[1:2] or "a big buffer" not in text.split(NL)[1]:
        wrong.append(f"page 1: {text[:200]!r}")
    # cells: each byte's two hex digits and its character, one key, at their columns
    lines = unescape(t.split(T)[2]).split(NL) if st == "ok" else []
    cells = {}
    for c in (l.split(T) for l in t.split(NL) if l.startswith("c" + T)):
        ln, col, n = int(c[1]), int(c[2]), int(c[3])
        cells.setdefault(c[4], []).append(lines[ln - 1][col - 1 : col - 1 + n] if ln <= len(lines) else "")
    # (a field's bytes share one key: tests/fields.py checks those)
    odd = [(k, v) for k, v in cells.items() if k.startswith("+") and (len(v) != 2 or not (v[1] == "." or chr(int(v[0], 16)) == v[1]))]
    # its bytes' own keys (16 a row shown; folded rows have none), or a field's (typed by its debug info)
    plain = [k for k in cells if k.startswith("+")]
    if not cells or (plain and len(plain) % 16) or odd:
        wrong.append(f"cells: {len(cells)} keys, {odd[:3]}")
    st, t = ask("page", big + T + "512")
    if st != "ok" or "+1ff000" not in t:
        wrong.append(f"page 512: {t[:200]!r}")
    st, t = ask("page", big + T + "513")
    if st != "no":
        wrong.append(f"page 513 given: {t[:100]!r}")
# a mapping without chunks has pages too: the program's own starts with its ELF header
first = sorted(l.split(T)[1] for l in index.split(NL) if T + "pages" + T in l and l.split(T)[1].startswith("map-"))
st, t = ask("page", first[0] + T + "1") if first else ("no", "no mapping has pages")
if st != "ok" or "7f 45 4c 46" not in t:
    wrong.append(f"mapping page: {t[:200]!r}")
# rows like the one before are folded: the big buffer's B's are one line, not 256
st, t = ask("page", (pages[0][1] if pages else "") + T + "2")
if st == "ok" and unescape(t.split(T)[2]).count(NL) > 4:
    wrong.append("page 2 not folded")
print("; ".join(wrong), end="")
p.stdin.close()
sys.exit(1 if wrong else 0)
