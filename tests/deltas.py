#!/usr/bin/env python3
"""deltas.py HEAPPOPOTAMUS PROGRAM [LOOKS] [SCALE]: what a window builds from heappopotamus's
deltas (lopan's index-delta: marks drop a node's records, the delta's are taken) is, after every
look, what the whole index says. Prints the owners that differ; exits 1 if any did."""
import subprocess, sys, time

hp, program = sys.argv[1], sys.argv[2]
looks = int(sys.argv[3]) if len(sys.argv) > 3 else 6
scale = sys.argv[4] if len(sys.argv) > 4 else "1.2"
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)

def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip("\n")
    return p.stdout.read(int(head.split("\t")[1])).decode(errors="replace")

def owner(line):
    f = line.split("\t")
    return f[2] if f[0] in ("e", "r") else f[1]

def records(lines):
    rs = {}
    for l in lines:
        if l and not l.startswith("lopan\t"):
            rs.setdefault(owner(l), []).append(l)
    return rs

T = "\t"
view = "\n" + T.join(["0", "0", "3000", "3000", scale, "", "150"])  # no flags, then the view
argv = program.split()  # the program, then its arguments: each a field after the (empty) grain
ask("open", T.join([argv[0], "address"] + argv[1:]))
out = ask("index-delta", "").split("\n")
version, have = out[0].split()[-1], records(out[1:])
bad = 0
for i in range(looks):
    time.sleep(1.5)
    ask("refresh", view)
    d = ask("index-delta", version).split("\n")
    version = d[0].split()[-1]
    marks = ("node", "drop")  # each with a kind after its id, or none
    for l in d[1:]:
        f = l.split("\t")
        if f[0] in marks:
            have.pop(f[1], None)
    for o, ls in records([l for l in d[1:] if l.split("\t")[0] not in marks]).items():
        have.setdefault(o, []).extend(ls)
    w = ask("index-delta", "0").split("\n")  # a version never sent: the whole
    version, whole = w[0].split()[-1], records(w[1:])
    differ = [o for o in set(whole) | set(have) if sorted(whole.get(o, [])) != sorted(have.get(o, []))]
    if differ:
        bad += 1
        print(f"look {i}: {len(differ)} owners differ, e.g. {sorted(differ)[:3]}")
    have = whole
p.stdin.close()
sys.exit(1 if bad else 0)
