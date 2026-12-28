#!/usr/bin/env python3
"""py_moment.py HEAPPOPOTAMUS PYTHON [SECONDS]: a Python program whose threads replace objects without a pause: no row of a
type's page may mix two objects. All that an object here refers to says its number. Prints what is wrong, then how many
values were right."""
import os, random, re, subprocess, sys, tempfile, time

PROGRAM = '''import sys, threading
sys.setswitchinterval(0.0005)
class Session:
    def __init__(self, n):
        self.num = n; self.name = "n%d" % n; self.half = n + 0.5; self.pair = (n, "p%d" % n)
class Slotted:
    __slots__ = ("num", "name", "half")
    def __init__(self, n):
        self.num = n; self.name = "n%d" % n; self.half = n + 0.5
class Loose:
    def __init__(self, n):
        self.__dict__ = {"num": n, "name": "n%d" % n, "half": n + 0.5}
def churn(first):
    kept = [None] * 10000
    n = first
    while True:
        for i in range(len(kept)):
            n += 1
            kept[i] = (Session, Slotted, Loose)[i % 3](n)
for k in range(1, 5):
    threading.Thread(target=churn, args=(k * 100000000,)).start()
'''
hp, python = sys.argv[1:3]
seconds = float((sys.argv[3:] or ["20"])[0])
home = tempfile.mkdtemp()
open(home + "/main.py", "w").write(PROGRAM)
serve = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=home, XDG_CACHE_HOME=home, XDG_CONFIG_HOME=home,
                                  PYTHONDONTWRITEBYTECODE="1"))
unescape = lambda s: re.sub(r"\\(.)", lambda m: {"n": "\n", "t": "\t"}.get(m[1], m[1]), s)
CLASSES = "Session", "Slotted", "Loose", "tuple"


def ask(word, body=""):
    data = body.encode()
    serve.stdin.write(f"{word}\t{len(data)}\n".encode() + data)
    serve.stdin.flush()
    return serve.stdout.read(int(serve.stdout.readline().split(b"\t")[1])).decode(errors="replace")


def boxes():
    """the classes' boxes, those the map has by now"""
    ask("refresh", "\n" + "\t".join(["0", "0", "300000", "300000", "9", "", "150"]))
    said = [line.split("\t") for line in ask("index-delta", "0").split("\n")]
    return {c: f[1] for f in said for c in CLASSES if f[0] == "n" and unescape(f[1]).endswith("." + c)}


ask("open", "\t".join([python, "type", home + "/main.py"]))
box, right, unknown, wrong, rng, looks = {}, dict.fromkeys(CLASSES, 0), 0, [], random.Random(2), 0
end = time.time() + 40 + seconds
while time.time() < end:
    if len(box) < 3 or looks % 40 == 0:
        first = len(box) < 3
        box.update(boxes())
        if first and len(box) >= 3:
            end = time.time() + seconds
    looks += 1
    if not box:
        time.sleep(0.2)
        continue
    of = rng.choice(sorted(box))
    said = ask("files", f"{box[of]}\t{rng.randint(1, 30)}\tvalues").rstrip("\n").split("\t")
    rows = {}
    for line in unescape(said[3]).split("\n") if len(said) > 3 else []:
        f = [unescape(x) for x in line.split("\t")]
        if len(f) > 5 and f[4][:1] == "f":
            rows.setdefault(f[0], []).append(f[5])
    for row in rows.values():
        told = {}
        for value in row:
            name, _, says = value.partition(" = ")
            says = says.split(", made by")[0]
            number = re.fullmatch(r'"?[np]?(\d{9,})(?:\.5)?"?', says)
            if number:
                told[name] = number[1]
            unknown += says == "?"
        if len(set(told.values())) > 1:
            wrong.append(f"{of}: {'; '.join(row)[:160]}")
        elif len(told) > 1:
            right[of] += len(told) - 1
serve.stdin.close()
serve.wait(20)
for w in wrong[:6]:
    print(w)
if wrong:
    print(f"{len(wrong)} rows of two objects,", end=" ")
print(f"{sum(right.values())} right ({', '.join(f'{c} {n}' for c, n in right.items())}), {unknown} unknown, {looks} looks")
sys.exit(bool(wrong) or min(right[c] for c in CLASSES[:3]) < 100)
