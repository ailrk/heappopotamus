#!/usr/bin/env python3
"""listed.py HEAPPOPOTAMUS SLOW_READS PROGRAM [ARG...]: a Haskell program (toys/hs/Orders.hs) that collects all of its heap many times a
second, by a heappopotamus that for a while is held up between listing the heap's blocks and reading them: the orders that live are not
told as gone, nor as new when they are back. Prints what isn't so; to stderr what was seen."""
import os, re, subprocess, sys, tempfile, time

hp, slow, *program = sys.argv[1:]
home = tempfile.mkdtemp()
flag = os.path.join(home, "slow")
serve = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=home, XDG_CACHE_HOME=home, XDG_CONFIG_HOME=home, SLOW_WHILE=flag,
                                  LD_PRELOAD=slow + (":" + os.environ["LD_PRELOAD"] if os.environ.get("LD_PRELOAD") else "")))
unescape = lambda s: re.sub(r"\\(.)", lambda m: {"n": "\n", "t": "\t"}.get(m[1], m[1]), s)
number = lambda name: int((re.search(r"\b(1\d{5})\b", name) or [0, 0])[1])


def ask(word, body=""):
    data = body.encode()
    serve.stdin.write(f"{word}\t{len(data)}\n".encode() + data)
    serve.stdin.flush()
    return serve.stdout.read(int(serve.stdout.readline().split(b"\t")[1])).decode(errors="replace")


def look(view, have="0"):
    ask("refresh", "\n" + "\t".join(map(str, view)))
    return ask("index-delta", have)


opened = ask("open", "\t".join([program[0], "type", *program[1:]]))
pid = re.search(r"\(pid (\d+)\)", opened)[1]
# where GHC counts its collections (`stats`): that is read first, before the heap is
symbols = subprocess.run(["nm", program[0]], capture_output=True, text=True).stdout
stats = int(re.search(r"^(\w+) \w stats$", symbols, re.M)[1], 16)
base = min(int(l.split("-")[0], 16) for l in open(f"/proc/{pid}/maps") if l.rstrip().endswith(os.path.realpath(program[0])))
stats += base if stats < base else 0
box, till = "", time.time() + 40
while not box and time.time() < till:
    time.sleep(0.5)
    records = [l.split("\t") for l in look([0, 0, 30000, 30000, 0.1, "", 150]).split("\n")]
    box = next((unescape(f[1]) for f in records if f[0] == "n" and f[1].startswith("type/") and "Main.Order" in f[1]), "")
up = {unescape(f[1]): unescape(f[2]) for f in records if f[0] == "n"}
places = {unescape(f[1]): [float(v) for v in f[2:6]] for f in records if f[0] == "b"}
if not box:
    print("no type Main.Order", end="")
    sys.exit(1)
x, y, w, h = places[box]
while up[box]:
    box = up[box]
    x, y = x + places[box][0], y + places[box][1]
near = [x, y, x + w, y + h, 1200 / w, "", 150]

names, version, wrong, seen, unsure = {}, "0", [], [], 0
ever = set() # every text that a box had
for step in range(14):
    slowly = 5 <= step < 10
    if slowly and not os.path.exists(flag):
        with open(flag, "w") as f:
            f.write(f"{stats:x}")
    if not slowly and os.path.exists(flag):
        os.unlink(flag)
    time.sleep(1.1)
    said = look(near, version)
    version = said.split("\n")[0].split()[-1]
    new, gone, before = [], [], dict(names)
    for f in (l.split("\t") for l in said.split("\n")):
        i = unescape(f[1]) if len(f) > 1 else ""
        if not i.startswith("box/"):
            continue
        if f[0] == "n":
            names[i] = unescape(f[-1])
        elif f[0] == "drop":
            names.pop(i, 0)
            gone += [i] if len(f) < 3 or not f[2] else []
            unsure += len(f) > 2 and f[2] == "hidden"
        elif f[0] == "node" and len(f) > 2 and f[2] == "new":
            new.append(i)
    seen.append(len(names))
    if step < 2:
        ever |= set(names.values())
        continue
    # the program has the last 3,000 numbers, and of one that was written the later one, whose second number says when
    live = max(map(number, names.values()), default=0) - 2900
    written = {number(s) for s in [*before.values(), *names.values()] if len(re.findall(r"\b1\d{5}\b", s)) > 1}
    for i in gone:
        s = before[i]
        if number(s) > live and (len(re.findall(r"\b1\d{5}\b", s)) > 1 or number(s) not in written):
            wrong.append(f"look {step}: {s} is told as gone, and lives")
    for i in new:
        if names[i] in ever:
            wrong.append(f"look {step}: {names[i]} is told as new, and was there")
    ever |= set(names.values())
print(f"{seen} boxes, {unsure} not sure", file=sys.stderr)
serve.stdin.close()
serve.wait(20)
print(f"{len(wrong)}: " + "; ".join(wrong[:6]) if wrong else "", end="")
sys.exit(bool(wrong))
