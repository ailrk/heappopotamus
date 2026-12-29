#!/usr/bin/env python3
"""sparse.py HEAPPOPOTAMUS SPARSE: a table that is almost empty, by shape: it has room only for what hangs from it, and what comes into it or
goes moves nothing else. SPARSE: toys/sparse.c. Prints what is wrong; exits 1 if anything is."""
import os, re, shutil, signal, subprocess, sys, tempfile, time

hp, sparse = sys.argv[1:3]
T, NL = "\t", "\n"
wrong = []
state = tempfile.mkdtemp()
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=state))

def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().split(b"\t")[1])).decode(errors="replace")

def look(sel=""):
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.05", sel, ""]))

def boxes(count, site="site-entry_new"):
    """the entries' boxes from the corner of theirs, as soon as there are so many; and its own size"""
    for _ in range(50):
        look()
        kids, at = [], {}
        for l in ask("index-delta", "0").split(NL):
            f = l.split(T)
            if f[0] == "n" and f[2] == site:
                kids.append(f[1])
            if f[0] == "b":
                at[f[1]] = [float(x) for x in f[2:6]]
        if len(kids) == count:
            return {k: at[k] for k in kids}, at[site]
        time.sleep(0.1)
    wrong.append(f"{count} entries are on the map ({len(kids)})")
    return {}, [0, 0, 1, 1]

pid = int(re.search(r"\(pid (\d+)\)", ask("open", T.join([sparse, "site"])))[1])
log = os.path.join(state, "heappopotamus", os.path.basename(sparse) + ".log")
said = None
while not said:
    time.sleep(0.1)
    said = re.search(r"table (0x\w+)", open(log).read() if os.path.exists(log) else "")
# the shape that begins at the table
table = said[1]
look(table)
ask("grain", "shape")
before, box = boxes(8)
full = sum(w * h for _, _, w, h in before.values()) / (box[2] * box[3])
if full < 0.15: # (a cell is as deep as makes room for a level more)
    wrong.append(f"the table's box is as big as what hangs in it asks for (full to {100 * full:.1f}%)")
# one more than eight, and that one goes again: the first time there may have to be more room, and then all stays
for sig, count, may_move in ((signal.SIGUSR1, 9, True), (signal.SIGUSR2, 8, False), (signal.SIGUSR1, 9, False), (signal.SIGUSR2, 8, False)):
    os.kill(pid, sig)
    after, _ = boxes(count)
    if not may_move and any(after[k] != before[k] for k in before.keys() & after.keys()):
        wrong.append(f"what stays in the table stays where it is ({len(before)} and then {count})")
    before = after
# an entry that is another kind's now, at the same word: each stands for itself
boxes(2, "site-other_new")
os.kill(pid, signal.SIGHUP)
others = list(boxes(3, "site-other_new")[0].values())
over = [(a, b) for i, a in enumerate(others) for b in others[:i]
        if a[0] < b[0] + b[2] and b[0] < a[0] + a[2] and a[1] < b[1] + b[3] and b[1] < a[1] + a[3]]
if over:
    wrong.append(f"none stands on another ({over})")
p.stdin.close()
p.wait()
shutil.rmtree(state)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
