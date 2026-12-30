#!/usr/bin/env python3
"""chosen_moves.py HEAPPOPOTAMUS PROGRAM [ARG...]: a collector moves the objects of a type of many (tests/chosen_moves.js) and others go: the
box of the chosen one, which stays, is there at every look under the same id, and is of that one. Prints what isn't so"""
import os, re, subprocess, sys, tempfile, time

hp, *program = sys.argv[1:]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
unescape = lambda t: re.sub(r"\\(.)", lambda m: {"t": T, "n": NL}.get(m[1], m[1]), t)
escape = lambda t: t.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state, XDG_CACHE_HOME=state))
place, up, wrong = {}, {}, []


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return unescape(p.stdout.read(int(p.stdout.readline().decode().split(T)[1])).decode(errors="replace"))


def look(chosen, view):
    ask("refresh", NL + T.join([*view, escape(chosen), "150", ""]))
    names = {}
    place.clear()
    up.clear()
    for row in ask("index-delta", "0").split(NL):
        f = row.split(T)
        if f[0] == "n":
            names[f[1]], up[f[1]] = f[7], f[2]
        elif f[0] == "b":
            place[f[1]] = [float(x) for x in f[2:6]]
    return names


def around(at):
    (x, y, w, h), at = place[at], up.get(at)
    while at in place:
        x, y, at = x + place[at][0], y + place[at][1], up.get(at)
    return [str(v) for v in (x + w * .1, y + h * .1, x + w * .9, y + h * .9)] + ["30"]


def number(says):
    m = re.search(r"\b1(\d{5})\b", says)
    return int(m[1]) if m else -1


ask("open", T.join([program[0], "type"] + program[1:]))
one, view, end = None, ["0", "0", "30000", "30000", "30"], time.time() + 40
while not one and time.time() < end:
    names = look("", view)
    near = next((i for i in names if i.startswith("thousand/2/") and "Leaf" in i), None)
    if near:
        view = around(near)
    one = next((i for i, n in names.items() if i.startswith("box/") and "Leaf" in i and number(n) % 12 == 0), None)
    time.sleep(0.2)
if one:
    its, lost, others = number(names[one]), 0, []
    for _ in range(60):
        names = look(one, ["0", "0", "1", "1", "0.01"])
        lost += one not in names
        if one in names and number(names[one]) != its:
            others.append(names[one])
        time.sleep(0.15)
    if others:
        wrong.append(f"it was {its}, and is another: {others[:3]}")
    if lost > 3: # (a heap can be unreadable for a look)
        wrong.append(f"no box at {lost} of 60 looks")
else:
    wrong.append("no leaf that stays has a box")
p.stdin.close()
p.wait(20)
print("; ".join(wrong)[:900], end="")
sys.exit(bool(wrong))
