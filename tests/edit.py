#!/usr/bin/env python3
"""edit.py HEAPPOPOTAMUS PROGRAM: a page's bytes and fields are written as lopan asks (`edit`, `write EDIT
<empty> TEXT`): a byte of the big buffer changed and put back by its undo, a write with an id of what the
bytes were before refused (stale), a value that is none refused with why, a field written as a number,
and nothing to write with in what may not be written (the program's own code). Prints what was wrong;
exits 1 if anything was."""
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

def escape(s):
    return s.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")

def page(i, k=1):
    st, t = ask("files", i + T + str(k))
    f = t.rstrip(NL).split(T)
    spans = [[unescape(x) for x in l.split(T)] for l in unescape(f[3]).split(NL) if l] if len(f) > 3 else []
    return unescape(f[2]).split(NL) if len(f) > 2 else [], spans

def shown(lines, x):
    return lines[int(x[0]) - 1][int(x[1]) - 1 : int(x[1]) - 1 + int(x[2])]

def write(edit, text):
    """DONE, UNDO (an operation: its fields), MESSAGE"""
    st, t = ask("edit", T.join(["write", escape(edit), "", escape(text)]))
    f = [unescape(x) for x in t.split(T)]
    return st, f[0] if f else "", f[1].split(T) if len(f) > 1 and f[1] else [], f[2] if len(f) > 2 else ""

wrong = []
argv = program.split()  # the program, then its arguments: each a field after the (empty) grain
ask("open", T.join([argv[0], "address"] + argv[1:]))
time.sleep(1.5)
ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
_, index = ask("index-delta", "0")
for _ in range(6):  # into the big buffer's group, following it as the map settles
    boxes = {l.split(T)[1]: l.split(T) for l in index.split(NL) if l.startswith("b" + T)}
    x, y, w, h = map(float, boxes["mmapped"][2:6])
    ask("refresh", NL + T.join([str(x), str(y), str(x + w), str(y + h), "20", "", "150"]))
    time.sleep(0.3)
    _, index = ask("index-delta", "0")
pages = [l.split(T) for l in index.split(NL) if l.startswith("a" + T) and l.split(T)[2] == "pages"]
big = [f[1] for f in pages if f[3] == "512"]
if not big:
    wrong.append("no big buffer to write in")
else:
    big = big[0]
    lines, spans = page(big)
    cells = [x for x in spans if len(x) > 7 and x[7].startswith("b")]
    if len(cells) < 16:
        wrong.append(f"the big buffer's bytes cannot be written: {len(cells)} cells with an id")
    else:
        x = cells[0]
        old = shown(lines, x)
        new = "5a" if old != "5a" else "41"
        st, done, undo, message = write(x[7], new)
        lines2, spans2 = page(big)
        x2 = [y for y in spans2 if y[:3] == x[:3] and len(y) > 7][0]
        if (st, done) != ("ok", "1") or shown(lines2, x2) != new or undo[:1] != ["write"] or len(undo) != 4:
            wrong.append(f"write: {st} {done} {message!r}, shows {shown(lines2, x2)!r} for {new!r}, undo {undo}")
        # the id of before: what it says the byte was, it is not any more
        st, done, _, message = write(x[7], "00")
        if (st, done) != ("ok", "0") or "changed" not in message:
            wrong.append(f"a stale write: {st} {done} {message!r}")
        # no value: refused, with what one is
        st, done, _, message = write(x2[7], "zz")
        if (st, done) != ("ok", "0") or "hex" not in message:
            wrong.append(f"a write of no value: {st} {done} {message!r}")
        # its undo puts it back, and answers with the redo
        if len(undo) == 4:
            st, done, redo, message = write(undo[1], undo[3])
            lines3, _ = page(big)
            if (st, done) != ("ok", "1") or shown(lines3, x) != old or redo[:1] != ["write"] or redo[3:] != [new]:
                wrong.append(f"undo: {st} {done} {message!r}, shows {shown(lines3, x)!r} for {old!r}, redo {redo}")
    # a field (a word that is a pointer, or one its debug info names): written whole, as a number
    ask("refresh", NL + T.join(["0", "0", "3000", "3000", "3", "", "150"]))
    time.sleep(0.5)
    ask("refresh", "")
    _, now = ask("index-delta", "0")
    small = [l.split(T)[1] for l in now.split(NL) if l.startswith("a" + T) and l.split(T)[2] == "pages" and l.split(T)[1] != big]
    field = None
    for i in small[:300]:
        lines, spans = page(i)
        got = [x for x in spans if len(x) > 7 and re.fullmatch(r"[fnr][0-9a-f]+\.[0-9a-f]{16}(@[0-9a-f:]+)?(~[0-9]+)?", x[7])]
        if got:
            field = (i, got[0])
            break
    if not field:
        wrong.append("no field of 8 bytes with an id to write it by")
    else:
        i, x = field
        was = re.split("[@~]", x[7].split(".")[1])[0]
        # where its 8 bytes are shown (once written it may be a field no more: a pointer to nothing)
        at = [y[:3] for y in spans if len(y) > 4 and y[4] == x[4] and y[2] == "2"]
        st, done, undo, message = write(x[7], "0x1122334455667788")
        lines, _ = page(i)
        row = "".join(shown(lines, y) for y in at)
        if (st, done) != ("ok", "1") or row != "8877665544332211" or undo[3:] != ["x:" + was]:
            wrong.append(f"a field's write: {st} {done} {message!r}, shows {row}, undo {undo}")
        if len(undo) == 4:
            st, done, _, message = write(undo[1], undo[3])
            lines, _ = page(i)
            row = "".join(shown(lines, y) for y in at)
            if done != "1" or row != was:
                wrong.append(f"a field's undo: {done} {message!r}, shows {row} for {was}")
        st, done, _, message = write(x[7], "1.5.2")
        if done != "0":
            wrong.append(f"a field written with no number: {done}")
        # a number that does not fit its 8 bytes, or is too long to be read whole: refused, not written as another
        for text in ["99999999999999999999", "-9223372036854775809", "0" * 66 + "5"]:
            st, done, _, message = write(x[7], text)
            if done != "0":
                wrong.append(f"{text[:24]} written into 8 bytes: {done} {message!r}")
    # what may not be written has nothing to write it with: the program's own file, mapped read-only
    first = sorted(f[1] for f in pages if f[1].startswith("map-"))
    lines, spans = page(first[0]) if first else ([], [])
    if not spans or [x for x in spans if len(x) > 7 and x[7]]:
        wrong.append("a read-only mapping's bytes have ids to write them by")
    # an id no page gave, and another operation
    st, done, _, message = write("b1.00", "00")
    st2, t2 = ask("edit", "rename\tx\t\ty")
    if done != "0" or not t2.startswith("0" + T):
        wrong.append(f"a write nowhere: {done} {message!r}; another operation: {t2[:40]!r}")
print("; ".join(wrong), end="")
p.stdin.close()
sys.exit(1 if wrong else 0)
