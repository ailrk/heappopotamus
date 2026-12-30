#!/usr/bin/env python3
"""chosen.py HEAPPOPOTAMUS [--still] [--attached] PROGRAM [ARG...]: the lines of an object that is chosen on the map by type (tests/chosen.c, chosen_hub.py):
what it leads to and who holds it, each once with how often, as it is now; and none when it isn't chosen any more. --still: a program where
it leads to the same all the time (toys/hs/Chosen.hs); the lines are looked at for 6 s. --attached:
the program runs already, and goes on afterwards. Prints what is wrong."""
import os, re, subprocess, sys, tempfile, time

hp, *program = sys.argv[1:]
flags = [a for a in program[:2] if a in ("--still", "--attached")]
still, attached, program = "--still" in flags, "--attached" in flags, program[len(flags):]
running = subprocess.Popen(program, stdout=subprocess.DEVNULL) if attached else None
if running:
    time.sleep(2)
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
unescape = lambda t: re.sub(r"\\(.)", lambda m: {"t": T, "n": NL}.get(m[1], m[1]), t)
escape = lambda t: t.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state, XDG_CACHE_HOME=state))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().decode().split(T)[1])).decode(errors="replace")


def look(chosen=""):
    """the names of the boxes, and the lines, of the map as it is now"""
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "30", escape(chosen), "150", ""]))
    names, lines = {}, []
    for row in ask("index-delta", "0").split(NL):
        f = [unescape(x) for x in row.split(T)]
        if f[0] == "n":
            names[f[1]] = f[7]
        elif f[0] == "e":
            lines.append((f[2], f[3], int(f[4])))
    return names, lines


def of(names, lines, hub):
    """the hub's lines as (way, the number of the object at the other end, how often)"""
    # (an owner's is 100 and more; in Haskell the hub's comes before it)
    first = lambda name: re.search(r"\b10\d\b", name) or re.search(r"\d+", name) or [-1]
    number = lambda i: int(first(names.get(i, ""))[0]) if i.startswith("box/") else i
    out = sorted((number(b), n) for a, b, n in lines if a == hub)
    held = sorted((number(a), n) for a, b, n in lines if b == hub)
    return out, held


ask("open", T.join([str(running.pid), "type"] if running else [program[0], "type", *program[1:]]))
wrong, hub, turns, holders, end, since = [], None, set(), None, time.time() + 40, None
while time.time() < end and (not hub or (time.time() < since + 6 if still else len(turns) < 3) or holders != [(100, 1), (101, 1)]):
    names, lines = look(hub or "")
    if not hub:
        boxes = lambda kind: [i for i in names if re.match(rf"box/[^/]*/([^/]*[.!])?{kind}\b", i)]
        hub = boxes("Hub")[0] if boxes("Hub") and len(boxes("Leaf")) == 9 and len(boxes("Owner")) == 3 else None
        since = time.time()
        time.sleep(0.3)
        continue
    out, held = of(names, lines, hub)
    if held:
        holders = held
    turn = [x for x in out if x not in ((1, 2), (2, 1))]
    if len(out) != 3 or len(turn) != 1 or turn[0][1] != 1 or turn[0][0] not in range(3, 9):
        if out or turns:
            wrong.append(f"it leads to {out}, not to 1 twice, to 2, and to one of 3 to 8")
            break
    else:
        turns.add(turn[0][0])
    time.sleep(0.4)
if not hub:
    wrong.append("the hub or the leaves have no boxes")
elif not wrong and still and turns != {3}:
    wrong.append(f"it leads to {turns}, not to 3")
elif not wrong and not still and len(turns) < 3:
    wrong.append(f"where it leads to changes, and the lines stay: {turns}")
if hub and holders != [(100, 1), (101, 1)]:
    wrong.append(f"it is held by {holders}, not by 100 and 101")
names, lines = look()
left = [x for x in lines if x[0].startswith(("box/", "object/")) or x[1].startswith(("box/", "object/"))]
if left:
    wrong.append(f"it isn't chosen any more, and {len(left)} lines stay")
p.stdin.close()
p.wait(20)
if running:
    time.sleep(0.5)
    if running.poll() is not None:
        wrong.append(f"the program ended ({running.returncode}) as heappopotamus left it")
    running.kill()
    running.wait()
print("; ".join(wrong), end="")
