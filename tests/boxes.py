#!/usr/bin/env python3
"""boxes.py HEAPPOPOTAMUS TYPE LOOKS PROGRAM [ARG...]: near a type (its id has TYPE in it) whose objects each say a number of their own of
six digits, and come and go (toys/orders.c, toys/orders.py, toys/hs/Orders.hs): each object has a box, a box stays with its object and in its place, and
what is told as new or as gone is that. Prints what isn't so; to stderr what was seen."""
import os, re, subprocess, sys, tempfile, time

hp, kind, looks, *program = sys.argv[1:]
home = tempfile.mkdtemp()
serve = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=home, XDG_CACHE_HOME=home, XDG_CONFIG_HOME=home))
unescape = lambda s: re.sub(r"\\(.)", lambda m: {"n": "\n", "t": "\t"}.get(m[1], m[1]), s)
wrong = []


def ask(word, body=""):
    data = body.encode()
    serve.stdin.write(f"{word}\t{len(data)}\n".encode() + data)
    serve.stdin.flush()
    return serve.stdout.read(int(serve.stdout.readline().split(b"\t")[1])).decode(errors="replace")


def look(view, have="0"):
    ask("refresh", "\n" + "\t".join(map(str, view)))
    return ask("index-delta", have)


def records(said):
    """nodes: id -> (parent, name); boxes: id -> x, y, w, h"""
    nodes, places = {}, {}
    for line in said.split("\n"):
        f = line.split("\t")
        if f[0] == "n":
            nodes[unescape(f[1])] = (unescape(f[2]), unescape(f[-1]))
        elif f[0] == "b":
            places[unescape(f[1])] = tuple(map(float, f[2:6]))
    return nodes, places


def number(name):
    return int((re.search(r"\b(1\d{5})\b", name) or [0, 0])[1])


def end():
    serve.stdin.close()
    serve.wait(20)
    for w in wrong[:6]:
        print(w)
    sys.exit(bool(wrong))


ask("open", "\t".join([program[0], "type", *program[1:]]))
box, till = None, time.time() + 30
while not box and time.time() < till:
    time.sleep(0.5)
    nodes, places = records(look([0, 0, 30000, 30000, 0.1, "", 150]))
    box = next((i for i in nodes if i.startswith("type/") and kind in i), None)
if not box:
    wrong.append(f"no type {kind}")
    end()
if any(i.startswith("box/") for i in nodes):
    wrong.append("objects have boxes though nobody is near")
x, y, w, h = places[box]
up = nodes[box][0]
while up:
    x, y, up = x + places[up][0], y + places[up][1], nodes[up][0]
near = [x, y, x + w, y + h, 1200 / w, "", 150]

was, till = {}, time.time() + 10
while len(was) < 3000 and time.time() < till: # (a slow machine is still making them)
    time.sleep(0.2)
    said = look(near)
    nodes, places = records(said)
    was = {i: n[1] for i, n in nodes.items() if i.startswith("box/")}
place = {i: places[i] for i in was}
if len(was) < 2900: # (and there some are gone again before all are read)
    wrong.append(f"{len(was)} boxes for 3,000 orders")
    end()
for i, (px, py, pw, ph) in place.items():
    if px < 0 or py < 0 or px + pw > w + 0.01 or py + ph > h + 0.01:
        wrong.append(f"{was[i]}: its box isn't in its type's")
        break
if len(set(place.values())) != len(place):
    wrong.append("two boxes in one place")
version, kept, new, gone, silent, a_gone = said.split("\n")[0].split()[1], 0, 0, 0, 0, None
for _ in range(int(looks)):
    time.sleep(1)
    said = look(near, version)
    version = said.split("\n")[0].split()[-1]
    told = {}
    for line in said.split("\n"):
        f = line.split("\t")
        if f[0] in ("node", "drop") and unescape(f[1]).startswith("box/"):
            told[unescape(f[1])] = (f[0], f[2] if len(f) > 2 else "")
    nodes, places = records(said)
    now = {i: s for i, s in was.items() if told.get(i, ("",))[0] != "drop"}
    now.update({i: nodes[i][1] for i in told if i in nodes})
    before, after = {number(s) for s in was.values()}, {number(s) for s in now.values()}
    for i, s in now.items():
        if i in was:
            kept += 1
            if number(s) != number(was[i]):
                wrong.append(f"the box of {was[i]} is that of {s} now")
            if i in places and places[i] != place[i]:
                wrong.append(f"{s} was moved")
        elif told[i][1] == "new":
            new += 1
            # (one that was written is made anew in Haskell: the same number, and another object)
            if number(s) in before and s in was.values():
                wrong.append(f"{s} is told as new, and was there")
        else:
            silent += 1
    for i, (what, how) in told.items():
        if what == "drop" and i in was:
            gone += not how
            silent += how == "hidden"
            a_gone = i
            if not how and number(was[i]) in after:
                wrong.append(f"{was[i]} is told as gone, and is there")
    place.update({i: places[i] for i in now if i in places})
    was = now
print(f"{kept} kept, {new} new, {gone} gone, {silent} not sure", file=sys.stderr)
if new < 5 * int(looks) // 2:
    wrong.append(f"only {new} told as new")

# a click on one: its page is of that object; and that of one that is gone says so
one = max(was, key=lambda i: number(was[i])) # (the oldest are gone soon)
near[5] = one
look(near)
page = unescape(ask("files", f"{one}\t1\tbytes\tpanel\t"))
if str(number(was[one])) not in page:
    wrong.append(f"the page of {was[one]}: {page[:200]}")
# the oldest go first, and their places to others at once: a page is of its box's object, or says that it isn't there
for i, s in sorted(was.items(), key=lambda x: number(x[1]))[:15]:
    page = unescape(ask("files", f"{i}\t1\tbytes\tpanel\t"))
    if str(number(s)) not in page and "gone" not in page and "can't be told" not in page:
        wrong.append(f"the page of {s} is another's: {page[:200]}")
    time.sleep(0.1)
if a_gone and "gone" not in ask("files", f"{a_gone}\t1\tbytes\tpanel\t"):
    wrong.append("the page of one that is gone doesn't say so")
end()
