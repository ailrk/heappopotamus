#!/usr/bin/env python3
"""layers.py HEAPPOPOTAMUS TOY: the map's own layers (memory, age, growing) on the toy, whose doings are
known: a buffer of 2 MB, a list pushed on five times a second, a table whose entries come and go but
which holds the same, things allocated once and kept. Prints what is wrong; exits 1 if anything is."""
import os, subprocess, sys, tempfile, time

hp, toy = sys.argv[1], sys.argv[2]
T, NL = "\t", "\n"
wrong = []
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=tempfile.mkdtemp()))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip(NL)
    return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")


def look():
    """the root's attributes, and each layer's values by node"""
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
    root, values = {}, {"memory": {}, "age": {}, "growing": {}, "spread": {}}
    for line in ask("index-delta", "0").split(NL):
        f = line.split(T)
        if f[0] != "a" or len(f) < 4:
            continue
        if f[2] in values:
            values[f[2]][f[1]] = int(f[3])
        elif f[1] == ".":
            root[f[2]] = f[3]
    return root, values


ask("hello", "3")
ask("open", toy + T + "site")
time.sleep(1.5)
root, v = look()
for name, drawing in [("memory", "tint"), ("age", "fade"), ("growing", "tint"), ("spread", "tint")]:
    if root.get("layer:" + name) != drawing or not root.get("layer-about:" + name):
        wrong.append(f"the layer {name} is not said as a {drawing} with a line about it: {root.get('layer:' + name)}")
if any("." in v[name] for name in v):
    wrong.append("the program's own box has a layer's value: its colour would be all one saw")
# memory: the buffer's site holds the most by far, in one small box; to one digit
sites = {k: n for k, n in v["memory"].items() if k.startswith("site-") and "/" not in k}
if sites.get("site-big_buffer") != 2000000 or max(sites, key=sites.get) != "site-big_buffer":
    wrong.append(f"memory: big_buffer's site is not the 2 MB that are the most: {sites}")
if int(root.get("layer-ran:memory", 0)) != len(sites) or len(v["memory"]) < 100:
    wrong.append(f"memory: {len(v['memory'])} values, {len(sites)} of sites, and layer-ran says {root.get('layer-ran:memory')}")
# growing: nothing known in the first seconds, and said so
if v["growing"] or "Not known yet" not in root.get("layer-about:growing", ""):
    wrong.append(f"growing: after a second it has {len(v['growing'])} values: '{root.get('layer-about:growing')}'")

time.sleep(12)
root, v = look()
# growing: the list grows, and where: some of its buckets. The table only churns: nothing of it has a value
if "site-list_push" not in v["growing"] or not any(k.startswith("site-list_push/") for k in v["growing"]):
    wrong.append(f"growing: the list that is pushed on has no value, or no bucket of it has: {sorted(v['growing'])[:6]}")
if any(k.startswith("site-table_put") for k in v["growing"]):
    wrong.append("growing: the table, which holds as much as before, has a value (or a bucket of it has)")
if any(k.startswith(("site-leak_some", "site-tree_insert", "site-big_buffer")) for k in v["growing"]):
    wrong.append("growing: what was allocated once and kept has a value")
if "over the last" not in root.get("layer-about:growing", ""):
    wrong.append(f"growing: it is not said over how long: '{root.get('layer-about:growing')}'")
# age: by birth (seconds from when it was first watched), so the table's entries are younger than what
# was allocated at the start and kept; what was not seen allocated (here the stacks' frames) is 0
age = v["age"]
if not age.get("site-table_put", 0) > age.get("site-leak_some", 99) or age.get("site-leak_some") != age.get("site-tree_insert"):
    wrong.append(f"age: table_put {age.get('site-table_put')}, leak_some {age.get('site-leak_some')}, tree_insert {age.get('site-tree_insert')}")
if age.get("site-(stacks)", 1) != 0:
    wrong.append(f"age: the stacks' frames, not seen allocated, are {age.get('site-(stacks)')}, not 0")

# spread: a hundred is as tight as can be, and nothing lies tighter; one chunk alone has none
loose = v["spread"]
if not loose.get("site-list_push", 0) >= 100 or min(loose.values()) < 100 or "site-big_buffer" in loose:
    wrong.append(f"spread: {sorted(loose.items())[:8]}")
p.stdin.close()
p.wait(20)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
