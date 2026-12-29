#!/usr/bin/env python3
"""fields.py HEAPPOPOTAMUS "PROGRAM ARGS" PATTERN...: the pages of a program's chunks and mappings say
what their bytes are (`c` cells with a field's note): each PATTERN (a regular expression) is in some
note. Its mappings are paged, then the chunks of its buckets, opened one by one (every region's), until
all are found. Each cell is at its hex digits or its character. Prints what was wrong; exits 1 if
anything was."""
import os, re, subprocess, sys, time

hp, program, patterns = sys.argv[1], sys.argv[2], sys.argv[3:]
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
time.sleep(float(os.environ.get("FIELDS_WAIT", "3")))  # (more on a slow machine: an emulated one)
notes, wrong, paged = set(), [], set()

def page(i, k=1):
    paged.add(i)
    st, t = ask("files", i + T + str(k))
    f = t.rstrip(NL).split(T)
    if st != "ok" or len(f) < 4 or not f[2]:
        return
    lines = unescape(f[2]).split(NL)
    for c in ([unescape(x) for x in l.split(T)] for l in unescape(f[3]).split(NL) if l):
        if len(c) < 5 or not c[4]:
            continue  # a colour alone, or a link: no cell
        ln, col, n = int(c[0]), int(c[1]), int(c[2])
        text = lines[ln - 1][col - 1 : col - 1 + n] if ln <= len(lines) else ""
        if not (n == 2 and re.fullmatch("[0-9a-f]{2}", text) or n == 1 and len(text) == 1):
            wrong.append(f"{i}: cell {c[:3]} on {text!r}")
        if c[4].startswith("f") and len(c) > 5 and c[5]:
            notes.add(c[5])

# (an end by the clock too: a mapping of many gigabytes is one id, and paged it had the test run for hours
# where a pattern did not come)
end = time.time() + float(os.environ.get("FIELDS_MOST", "180"))

def done():
    return time.time() > end or len(wrong) > 3 or len(paged) > 4000 or all(any(re.search(pt, n) for n in notes) for pt in patterns)

def absolute(i, rel, parent):
    x, y = 0.0, 0.0
    while i in rel:
        x, y, i = x + float(rel[i][2]), y + float(rel[i][3]), parent.get(i, "")
    return x, y

def sweep():
    """the map as it is now, gone through once"""
    _, index = ask("index-delta", "0")
    version = index.split(NL, 1)[0].split()[-1]
    # bucket after bucket, close up: the pages of the chunks each opens, until every pattern is in a note
    # boxes are relative to their parent's (boxes-relative): where each is, summed up its parents
    parent = {l.split(T)[1]: l.split(T)[2] for l in index.split(NL) if l.startswith("n" + T)}
    rel = {l.split(T)[1]: l.split(T) for l in index.split(NL) if l.startswith("b" + T)}

    boxes = []
    for i, b in rel.items():
        if "/" in i:
            x, y = absolute(i, rel, parent)
            boxes.append([b[0], i, str(x), str(y), b[4], b[5]])
    # round the groups (regions): each is looked into, the small ones too
    groups = {}
    for b in boxes:
        groups.setdefault(b[1].split("/")[0], []).append(b)
    picks = [g if len(g) <= 200 else [g[j * len(g) // 80] for j in range(80)] for g in groups.values()]
    order = []
    for k in range(max(map(len, picks), default=0)):
        order += [g[k] for g in picks if k < len(g)]
    # the mappings without chunks first (a library, a stack, a runtime's own heap: a page every megabyte),
    # then the buckets
    for l in index.split(NL):
        f = l.split(T)
        if l.startswith("a" + T) and f[2:3] == ["pages"] and f[1].startswith("map-"):
            for k in range(1, int(f[3]) + 1, 256):
                if done():
                    break
                page(f[1], k)
    for b in order[:600]:
        if done():
            break
        x, y, w, h = map(float, b[2:6])
        ask("refresh", NL + T.join(map(str, [x, y, x + w, y + h, 600 / max(w, h, 1), "", 150])))
        _, delta = ask("index-delta", version)
        version = delta.split(NL, 1)[0].split()[-1]
        ids = [l.split(T)[1] for l in delta.split(NL) if l.startswith("a" + T) and l.split(T)[2:3] == ["pages"]]
        for i in ids:
            if i not in paged and not done():
                page(i)

# (a program that was only starting has little in its heap yet, and of a mapping only a page every megabyte is asked for: once
# more then, with what has come since)
for k in range(5):
    if k and not done():
        time.sleep(1)
        paged.clear()
        ask("refresh", NL)
    if not done():
        sweep()
missing = [pt for pt in patterns if not any(re.search(pt, n) for n in notes)]
if missing:
    wrong.append(f"no note says {missing} (of {len(notes)}{', the time was up' if time.time() > end else ''})")
print("; ".join(wrong[:4]), end="")
p.stdin.close()
sys.exit(1 if wrong else 0)
