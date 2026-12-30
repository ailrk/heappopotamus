#!/usr/bin/env python3
"""broken_list.py HEAPPOPOTAMUS HELD-READS ORDERS: a list whose oldest goes and whose newest gets its place (toys/orders.c) can end in the
middle of the reading: `first` was read, and what it led to is the last one by now. heappopotamus is held at that very point
(tests/held_reads.c). What pointers had said of the others at the looks before still holds: all stay of their type, and each box stays.
Prints what isn't so"""
import os, re, subprocess, sys, tempfile, time

hp, held, program = (os.path.abspath(a) for a in sys.argv[1:4])
T, NL = "\t", "\n"
home = tempfile.mkdtemp()
flag = home + "/held"
first = next(l.split()[0] for l in subprocess.run(["nm", program], capture_output=True, text=True).stdout.split(NL) if l.endswith(" b first"))
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=home, XDG_CACHE_HOME=home, XDG_CONFIG_HOME=home, LD_PRELOAD=held, HELD_WHILE=flag, HELD_AT=first))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().split(b"\t")[1])).decode(errors="replace")


def look(view):
    ask("refresh", NL + T.join(map(str, view)))
    rows = [l.split(T) for l in ask("index-delta", "0").split(NL)]
    return {f[1]: (f[2], f[-1]) for f in rows if f[0] == "n"}, {f[1]: tuple(map(float, f[2:6])) for f in rows if f[0] == "b"}


ask("open", program + T + "type")
time.sleep(2)
nodes, places = look([0, 0, 30000, 30000, 0.1, "", 150])
box = next((i for i in nodes if i.startswith("type/order/")), "")
wrong = [] if box else [f"no type order: {[n[1] for n in nodes.values()][:9]}"]
if box:
    x, y, w, h = places[box]
    up = nodes[box][0]
    while up in places:
        x, y, up = x + places[up][0], y + places[up][1], nodes[up][0]
    near, was = [x, y, x + w, y + h, 1200 / w, "", 150], {}
    for k in range(8):
        time.sleep(1)
        if k in (2, 4):
            open(flag, "w").close()
        nodes, places = look(near)
        if k in (2, 4):
            os.remove(flag)
        now = {i: places[i] for i in nodes if i.startswith("box/")}
        kept = [i for i in now if i in was]
        name = nodes.get(box, ("", "none"))[1]
        many = int((re.search(r"x([\d,]+) ", name) or [0, "0"])[1].replace(",", ""))
        # (five in a fifth of a second go, and a look that was held stays for some)
        if many < 2900 or (was and len(kept) < 2600) or any(now[i] != was[i] for i in kept):
            wrong.append(f"look {k}: {name}; {len(now)} boxes, {len(kept)} kept, {sum(now[i] != was[i] for i in kept)} moved")
        was = now
p.stdin.close()
p.wait(20)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
