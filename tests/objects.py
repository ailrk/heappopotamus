#!/usr/bin/env python3
"""objects.py HEAPPOPOTAMUS PROGRAM FILE: what the box of a type opens on in a C++ or Rust program, against what the program writes
into FILE itself, a line for each object: its type, its address, its values. Each has its row in the table and its bytes, both of the
box's own type, with a panel; and nothing is offered to be changed there. Prints what is wrong."""
import os, re, subprocess, sys, tempfile, time

hp, program, file = sys.argv[1:4]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
wrong = []


def unescape(t):
    return re.sub(r"\\(.)", lambda m: {"t": "\t", "n": "\n"}.get(m[1], m[1]), t)


p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().decode().rstrip(NL).split(T)[1])).decode(errors="replace")


def files(*asked):
    back = ask("files", T.join(asked)).rstrip(NL).split(T)
    if len(back) < 4:
        return "", []
    return unescape(back[2]), [[unescape(f) for f in x.split(T)] for x in unescape(back[3]).split(NL) if x]


ask("open", T.join([program, "type", file]))
time.sleep(1.2)
for _ in range(4):
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "30", "", "150"]))
    time.sleep(0.3)
nodes = [[unescape(f) for f in l.split(T)] for l in ask("index-delta", "0").split(NL) if l.startswith("n" + T)]
truth = {}
for line in open(file):
    name, at, *values = line.rstrip(NL).split(T)
    truth.setdefault(name.replace("RcInner<", "Rc"), []).append((at, values))
for name, objects in truth.items():
    # (as Rust's older ones call it: RcBox<...>)
    box = next((n[1] for n in nodes if n[1].startswith("type/") and re.sub("^Rc(Inner|Box)<", "Rc", n[7]).startswith(name + "  ")), "")
    if not box:
        wrong.append(f"no box {name}")
        continue
    table, spans = files(box, "1", "values")
    shown, more = files(box, "1", "bytes")
    if any(len(s) > 7 and s[7] for s in spans + more):
        wrong.append(f"{name}: a value is offered to be changed")
    rows = [l for l in table.split(NL) if re.match(r"\s*\d+  ", l)]
    if len(rows) != len(objects):
        wrong.append(f"{name}: {len(rows)} rows for {len(objects)}")
    for at, values in objects:
        # a row has all of its values, each between spaces, in whatever column
        if not any(all(re.search(r"(?<!\S)" + re.escape(v) + r"(?!\S)", l) for v in values) for l in rows):
            wrong.append(f"{name} {at}: no row with {values}")
        if not re.search(re.escape(at) + r"\b", shown):
            wrong.append(f"{name} {at}: not among the bytes")
    panel, _ = files(box, "1", "values", "panel")
    if not any(all(v in panel for v in values) for _, values in objects):
        wrong.append(f"{name}: the panel has none of them: {panel[:200]!r}")
    if re.search(r"^ *header ", panel, re.M):
        wrong.append(f"{name}: the panel says a header, which only a language's runtime puts before an object's fields")
p.stdin.close()
p.wait(20)
print("; ".join(wrong[:8]), end="")
sys.exit(1 if wrong else 0)
