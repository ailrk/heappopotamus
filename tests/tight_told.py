#!/usr/bin/env python3
"""tight_told.py HEAPPOPOTAMUS PROGRAM: how tight the objects of each type lie, by type, against what the program says itself:
it writes a line for each object, TYPE ADDRESS SIZE, to the file it is given (toys/tight.cpp, toys/tight.rs). Prints what is
wrong; exits 1 if anything is."""
import os, re, subprocess, sys, tempfile, time

hp, program = sys.argv[1:3]
T, NL = "\t", "\n"
try:
    LINE = int(open("/sys/devices/system/cpu/cpu0/cache/index0/coherency_line_size").read())
except OSError:
    LINE = 64
state = tempfile.mkdtemp()
told = state + "/told"
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=state))


def ask(word, body=""):
    p.stdin.write(f"{word}{T}{len(body)}{NL}{body}".encode())
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().decode().split(T)[1])).decode()


ask("open", T.join([program, "type", told]))
index, had = [], 0
for _ in range(40):  # (until the program has told all and the map has it; from near: a library's own types are in a closed box)
    time.sleep(0.3)
    has = os.path.getsize(told) if os.path.exists(told) else 0
    ready, had = has and has == had, has
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "3", "", "150"]))
    index = [line.split(T) for line in ask("index-delta", "0").split(NL)]
    if ready and any(f[0] == "n" and "Coin" in f[7] and "x300 " in f[7] for f in index):
        break
p.stdin.close()
p.wait(10)
value = {f[1]: int(f[3]) for f in index if f[0] == "a" and f[2] == "spread"}
label = {f[1]: f[3] for f in index if f[0] == "l"}
name = {f[1]: f[7] for f in index if f[0] == "n"}
true, wrong = {}, []
for line in open(told) if had else []:
    kind, at, size = line.split()
    true.setdefault(kind, []).append((int(at, 16), int(size)))
for kind, all_ in true.items():  # (RcInner: Rust's Rc with its counters; RcBox: as older ones call it)
    lines = len({x for a, s in all_ for x in range(a // LINE, (a + s - 1) // LINE + 1)})
    least = -(-sum(s for _, s in all_) // LINE)
    boxes = [i for i in name if i.startswith("type/") and re.match(rf"(Rc(Inner|Box)<.*)?\b{kind}\b", name[i]) and f"x{len(all_)} " in name[i]]
    loose = (lines * 100 // least + 5) // 10 * 10
    says = f"On {lines} cache lines, {least} would do side by side: {loose // 100}.{loose // 10 % 10} times as many."
    if len(boxes) != 1:
        wrong.append(f"{kind}: {len(all_)} of them, and the boxes are {[n for n in name.values() if kind in n][:4]}")
    elif value.get(boxes[0]) != loose or (says not in label.get(boxes[0], "")) != (loose <= 100):
        wrong.append(f"{kind}: {says} The map: {value.get(boxes[0])}, '{label.get(boxes[0])}'")
if len(true) < 3:
    wrong.append(f"the program told {len(true)} types")
print("; ".join(wrong))
sys.exit(1 if wrong else 0)
