#!/usr/bin/env python3
"""steady.py HEAPPOPOTAMUS PROGRAM GROUP: zooming into GROUP and out again moves no top-level box
(a bucket opening or filling in it grows its columns down, not wider: wider would push all to its right).
Prints what moved; exits 1 if anything did."""
import subprocess, sys, time

hp, program, group = sys.argv[1], sys.argv[2], sys.argv[3]
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
T, NL = "\t", "\n"

def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip(NL)
    return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

def tops():
    idx = ask("index-delta", "0").split(NL)
    top = {l.split(T)[1] for l in idx if l.startswith("n" + T) and l.split(T)[2] == "."}
    return {l.split(T)[1]: l.split(T)[2:4] for l in idx if l.startswith("b" + T) and l.split(T)[1] in top}

far = "\n" + T.join(["0", "0", "30000", "30000", "0.05", "", "150"])  # no flags, then the view
argv = program.split()  # the program, then its arguments: each a field after the (empty) grain
ask("open", T.join([argv[0], "address"] + argv[1:]))
time.sleep(1.5)
ask("refresh", far)
# The program goes on, and its heap grows: the first time it is taller than it was first placed it takes room
# to grow in (a fifth more), and what is under it goes down, once. That is no doing of the zoom: it is waited for
def height():
    return next(float(l.split(T)[5]) for l in ask("index-delta", "0").split(NL) if l.startswith("b" + T + group + T))

at_first = height()
for _ in range(40):
    time.sleep(0.5)
    ask("refresh", far)
    if height() > at_first:
        break
first = tops()
idx = ask("index-delta", "0").split(NL)
x, y, w, h = next(list(map(float, l.split(T)[2:6])) for l in idx if l.startswith("b" + T + group + T))
for scale in ("0.5", "0.5", "0.5", "3"):  # its corner, close a while (the program goes on), then closer
    ask("refresh", "\n" + T.join([str(x), str(y), str(x + w / 4), str(y + h / 4), scale, "", "150"]))
    time.sleep(0.8)
ask("refresh", far)
moved = [f"{k} {first[k]} -> {v}" for k, v in tops().items() if k in first and first[k] != v]
print("; ".join(moved[:3]), end="")
p.stdin.close()
sys.exit(1 if moved else 0)
