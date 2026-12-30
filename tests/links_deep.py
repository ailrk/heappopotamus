#!/usr/bin/env python3
"""links_deep.py HEAPPOPOTAMUS PROGRAM SOURCE: `where` of tests/links_deep.c: of a line that blocks may come from further out than calls are kept
it isn't said that nothing does, but how far was looked. Prints what isn't so"""
import os, subprocess, sys, tempfile, time

hp, program, source = sys.argv[1:]
T, NL = "\t", "\n"
wrong = []
line = {k: next(n for n, l in enumerate(open(source), 1) if f"/* {k} */" in l) for k in ("nearest", "too far out", "freed")}
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=dict(os.environ, XDG_STATE_HOME=tempfile.mkdtemp()))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().split(b"\t")[1])).decode(errors="replace").split(NL)


def where(which):
    at = str(line[which])
    return [r.split(T) for r in ask("where", "50" + NL + T.join(["file", source, at, at]))[1:]]


ask("open", T.join([program, "site"]))
rows, end = [], time.time() + 20
while not any(r[0] == "at" for r in rows) and time.time() < end:
    time.sleep(0.3)
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "2", "", "150"]))
    rows = where("nearest")
if not any(r[0] == "at" for r in rows):
    wrong.append(f"the line that asks for them: {rows}")
for which in ("too far out", "freed"):
    if where(which) != [["none", "0", "nothing alive from here (up to 12 calls out)"]]:
        wrong.append(f"{which}: {where(which)}")
p.stdin.close()
p.wait(20)
print("; ".join(wrong)[:900], end="")
sys.exit(bool(wrong))
