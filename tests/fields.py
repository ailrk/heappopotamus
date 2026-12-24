#!/usr/bin/env python3
"""fields.py HEAPPOPOTAMUS PROGRAM PATTERN...: the pages of a program's chunks and mappings say what
their bytes are (`c` cells with a field's note): each PATTERN (a regular expression) is in some note.
A field's cells share a key, and each is at its hex digits or its character. Prints what was wrong;
exits 1 if anything was."""
import re, subprocess, sys, time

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
    return s.replace("\\n", NL).replace("\\t", T).replace("\\\\", "\\")

ask("open", program + T)
time.sleep(3)
_, index = ask("index-delta", "0")
for _ in range(3):  # everything open, close up
    ask("refresh", T.join(["-100000", "-100000", "100000000", "100000000", "50", "", "1"]))
    _, more = ask("index-delta", "")
    index += NL + more
ids = []
for l in index.split(NL):
    f = l.split(T)
    if l.startswith("a" + T) and len(f) > 3 and f[2] == "pages" and f[1] not in ids:
        ids.append(f[1])
notes, wrong = set(), []
for i in ids[:600]:
    st, t = ask("page", i + T + "1")
    if st != "ok":
        continue
    lines = unescape(t.split(T)[2]).split(NL)
    for c in (l.split(T) for l in t.split(NL) if l.startswith("c" + T)):
        ln, col, n = int(c[1]), int(c[2]), int(c[3])
        text = lines[ln - 1][col - 1 : col - 1 + n] if ln <= len(lines) else ""
        if not (n == 2 and re.fullmatch("[0-9a-f]{2}", text) or n == 1 and len(text) == 1):
            wrong.append(f"{i}: cell {c[1:4]} on {text!r}")
        if c[4].startswith("f") and len(c) > 5:
            notes.add(unescape(c[5]))
    if len(wrong) > 3:
        break
missing = [pt for pt in patterns if not any(re.search(pt, n) for n in notes)]
if missing:
    wrong.append(f"no note says {missing} (of {len(notes)})")
print("; ".join(wrong[:4]), end="")
p.stdin.close()
sys.exit(1 if wrong else 0)
