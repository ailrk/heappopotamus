#!/usr/bin/env python3
"""listed.py HEAPPOPOTAMUS SLOW_READS PROGRAM [ARG...]: a Haskell program (toys/hs/Orders.hs) that collects all of its heap many times a
second, by a heappopotamus whose readings are held up here and there: the orders that live are not told as gone, nor as new when they are
back. It takes luck to meet such a moment, and more programs help more than more looks do: twice six side by side. Of 0.5.0, which had the
fault, one to five of the twelve showed it. Prints what isn't so; to stderr what was seen."""
import os, re, subprocess, sys, tempfile, time

if sys.argv[1] != "--one":
    ways = ["5 300000", "20 20000"] * 3 # of a thousand readings so many, up to so many microseconds each
    wrong, seen = [], []
    for _ in range(2):
        for one in [subprocess.Popen([sys.executable, __file__, "--one", way, *sys.argv[1:]], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                     text=True) for way in ways]:
            out, err = one.communicate()
            wrong += [out or err[-300:]] if one.returncode or out else []
            seen += [err.strip()] if not one.returncode else []
    print(f"{len(seen)} of {2 * len(ways)} right: {'; '.join(sorted(set(seen)))}", file=sys.stderr)
    print(" | ".join(wrong[:3]), end="")
    sys.exit(bool(wrong))

slowly_so, hp, slow, *program = sys.argv[2:]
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


ask("open", "\t".join([program[0], "type", *program[1:]]))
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

LOOKS = 60
names, version, wrong, seen = {}, "0", [], []
ever = set() # every text that a box had
for step in range(LOOKS + 4):
    slowly = 5 <= step < LOOKS
    if slowly and not os.path.exists(flag):
        with open(flag, "w") as f:
            f.write(slowly_so)
    if not slowly and os.path.exists(flag):
        os.unlink(flag)
    time.sleep(0.1)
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
    if wrong:
        break
if sorted(seen)[len(seen) // 2] < 2900:
    wrong.append(f"most looks show too few of the 3,000: {seen}")
print(f"{min(seen[2:])} to {max(seen[2:])} boxes", file=sys.stderr)
serve.stdin.close()
serve.wait(20)
print(f"{len(wrong)}: " + "; ".join(wrong[:6]) if wrong else "", end="")
sys.exit(bool(wrong))
