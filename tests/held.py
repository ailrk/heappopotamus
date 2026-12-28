#!/usr/bin/env python3
"""held.py HEAPPOPOTAMUS TOY-HELD: a call site's name says how many of its chunks nothing was found to
point to (toys/held.c: a table of 1 MB of pointers, a list in a variable, 500 chunks dropped, one kept
only in a variable of main's). Prints what is wrong; exits 1 if anything is."""
import os, subprocess, sys, tempfile, time

hp, toy = sys.argv[1], sys.argv[2]
T, NL = "\t", "\n"
wrong = []
state = tempfile.mkdtemp()
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=state))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip(NL)
    return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")


def sites(grain):
    ask("grain", grain)
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
    names = {}
    for line in ask("index-delta", "0").split(NL):
        f = line.split(T)
        if len(f) > 7 and f[0] == "n" and f[2] == ".":
            names[f[1]] = f[7]
    return names


ask("hello", "3")
ask("open", toy + T + "site")
log = os.path.join(state, "heappopotamus", os.path.basename(toy) + ".log")
for _ in range(200):
    time.sleep(0.05)
    if os.path.exists(log) and "ready" in open(log).read():
        break
time.sleep(0.5)
by_site = sites("site")
# what was dropped: all of it, said shortly
if not by_site.get("site-lost_new", "").endswith("none pointed to"):
    wrong.append(f"the 500 dropped: '{by_site.get('site-lost_new')}'")
# held from anywhere in a chunk of 1 MB, by a variable, by a register saved on the stack: nothing said
for site, why in [("small_new", "held by a table of 1 MB, most of them past its first kilobytes"),
                  ("table_new", "held by a variable"), ("link_push", "a list held by a variable"),
                  ("kept_new", "kept in a variable of main's (a register, saved on the stack as it waits)")]:
    name = by_site.get("site-" + site, "")
    if not name or "pointed" in name:
        wrong.append(f"{site}, {why}: '{name}'")
# who holds whom is said of the sites from afar, too, where no chunk is shown: by the table past its first kilobytes
ask("grain", "site")
ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.001", "", "150"]))
index = ask("index-delta", "0").split(NL)
links = {tuple(l.split(T)[2:4]): int(l.split(T)[4]) for l in index if l.startswith("e" + T + "use" + T)}
if any(l.startswith("n" + T + "0x") for l in index) or links.get(("site-table_new", "site-small_new"), 0) < 1000:
    wrong.append(f"the table's site is not said to point to the small ones: {links}")
if [x for x in links if x[1] == "site-lost_new"]:
    wrong.append(f"something is said to point to what was dropped: {links}")
# and of the block that is picked, one of its site's many, and of a chunk: what is asked of them is who holds them
def held_by(picked):
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.001", picked, "150"]))
    index = ask("index-delta", "0").split(NL)
    return {f[2] for f in (l.split(T) for l in index) if f[:2] == ["e", "use"] and f[3] == picked}, index


blocks = {site: [l.split(T)[1] for l in index if l.startswith(f"n{T}site-{site}/")] for site in ("small_new", "lost_new")}
if min(map(len, blocks.values())) < 2:
    wrong.append(f"the sites have not several blocks each: {blocks}")
for site, holders in [("small_new", {"site-table_new"}), ("lost_new", set())]:
    for block in (blocks[site][0], blocks[site][-1]):
        said, index = held_by(block)
        if said != holders:
            wrong.append(f"{block}, picked, is held by {said}, not {holders}")
        chunk = next((l.split(T)[1] for l in index if l.startswith(f"n{T}0x") and l.split(T)[2] == block), "")
        said, index = held_by(chunk)
        if not chunk or said != holders:
            wrong.append(f"{chunk} of {block}, picked, is held by {said}, not {holders}")
# a block whose chunks were shown before it was picked, too: then the pick alone changes the map
block = blocks["small_new"][0]
boxes = {f[1]: [float(v) for v in f[2:6]] for f in (l.split(T) for l in index) if f[0] == "b"}
x, y, w, h = boxes[block]
x, y = x + boxes["site-small_new"][0], y + boxes["site-small_new"][1]  # (each is said from its parent's corner)
view = [str(v) for v in (x, y, x + w, y + h)]
for picked, holders in [("", set()), (block, {"site-table_new"})]:
    ask("refresh", NL + T.join([*view, "40", picked, "150"]))
    index = ask("index-delta", "0").split(NL)
    said = {f[2] for f in (l.split(T) for l in index) if f[:2] == ["e", "use"] and f[3] == block}
    if said != holders or not any(l.startswith(f"n{T}0x") and l.split(T)[2] == block for l in index):
        wrong.append(f"{block}, in sight, '{picked}' picked: held by {said}, not {holders}")
# by address there are no call sites to say it of; and a shape is of parts of sites
if any("pointed" in n for n in sites("address").values()) or any("pointed" in n for n in sites("shape").values()):
    wrong.append("said by address, or of a shape")
p.stdin.close()
p.wait(20)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
