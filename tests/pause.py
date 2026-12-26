#!/usr/bin/env python3
"""pause.py HEAPPOPOTAMUS GROW: a program that goes on, and ends, during a pause. Paused, the map is
as it was, the view moved or not; the first refresh after says CHANGED 1 and the map is the program
as it ended. What changed is told once: asked again with no look between, paused or not, nothing did.
Prints what is wrong; exits 1 if anything is."""
import re, subprocess, sys, time

hp, grow = sys.argv[1], sys.argv[2]
T, NL = "\t", "\n"
far = T.join(["0", "0", "30000", "30000", "0.05", "", "150"])
near = T.join(["0", "0", "400", "400", "9", "", "150"])
wrong = []

def run(move):
    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)

    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        head = p.stdout.readline().decode().rstrip(NL)
        return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

    def chunks():
        return int(re.search(r"^n\t\.\t.*?\b(\d+) chunks", ask("index-delta", "0"), re.M)[1])

    how = "the view moved in the pause" if move else "the view still"
    ask("hello", "3")
    ask("open", T.join([grow, "address", "200", "2"]))
    ask("refresh", NL + far)
    before = chunks()
    ask("refresh", "paused" + NL + far)
    time.sleep(3)  # a thousand more, and it ends
    if move:
        ask("refresh", "paused" + NL + near)
    if chunks() != before:
        wrong.append(f"{how}: paused, {chunks()} chunks, {before} before")
    first = ask("refresh", "")
    if first.split(T)[0] != "1":
        wrong.append(f"{how}: the first refresh after the pause says CHANGED {first.split(T)[0]}")
    if chunks() < before + 1000:
        wrong.append(f"{how}: resumed, the map has {chunks()} chunks of {before} and 1000 more")
    p.stdin.close()
    p.wait(20)

def told_once(flags):
    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)

    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        return p.stdout.read(int(p.stdout.readline().decode().rstrip(NL).split(T)[1])).decode(errors="replace")

    def delta(have):
        head, _, rest = ask("index-delta", have).partition(NL)
        return head.split(" ")[-1], len(re.findall(r"^node\t.*\tnew$", rest, re.M))

    how = flags or "not paused"
    ask("hello", "3")
    ask("open", T.join([grow, "address", "200", "2"]))
    ask("refresh", NL + far)
    have, _ = delta("0")
    time.sleep(3)  # a thousand more, and it ends
    ask("refresh", NL + far)
    have, new = delta(have)
    if not new:
        wrong.append(f"{how}: nothing new after a look, though a thousand came")
    if flags:
        ask("refresh", flags + NL + far)
    have, again = delta(have)
    if again:
        wrong.append(f"{how}: {again} called new a second time")
    p.stdin.close()
    p.wait(20)

run(False)
run(True)
told_once("")
told_once("paused")
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
