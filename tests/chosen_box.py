#!/usr/bin/env python3
"""chosen_box.py HEAPPOPOTAMUS PROGRAM [SEED]: a type of many (tests/chosen_box.c) shows its objects by the thousand. The chosen one's box keeps
its id and is there at every look, whichever thousand its object is counted in as others come and go, also where the type shows all of them
in between; its page is of that object; and once it is freed the box is gone, also with another object in its very place. Prints what isn't so"""
import os, random, re, subprocess, sys, tempfile, time

hp, program, *seed = sys.argv[1:]
rand = random.Random(int(seed[0]) if seed else 1)
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
unescape = lambda t: re.sub(r"\\(.)", lambda m: {"t": T, "n": NL}.get(m[1], m[1]), t)
escape = lambda t: t.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")
pipe, said = state + "/pipe", state + "/said"
os.mkfifo(pipe)
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state, XDG_CACHE_HOME=state))
wrong, FAR, place, up = [], ["0", "0", "1", "1", "0.01"], {}, {}


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return unescape(p.stdout.read(int(p.stdout.readline().decode().split(T)[1])).decode(errors="replace"))


def look(chosen="", view=FAR):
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


def tell(line):
    before = len(open(said).readlines())
    to.write(line + NL)
    to.flush()
    end = time.time() + 10
    while len(open(said).readlines()) == before and time.time() < end:
        time.sleep(0.01)
    return open(said).readlines()[-1].strip()


def leaves(names):
    """so many the type says it has"""
    name = next((n for i, n in names.items() if i.startswith("type/Leaf")), "")
    m = re.search(r"x([\d,]+)", name)
    return int(m[1].replace(",", "")) if m else 0


def page(box):
    return ask("files", f"{box}\t1\tbytes\tpanel\t")


def finish():
    to.close()
    p.stdin.close()
    p.wait(20)
    print("; ".join(wrong)[:900], end="")
    sys.exit(bool(wrong))


ask("open", T.join([program, "type", pipe, said]))
to = open(pipe, "w")
one, view, end = None, ["0", "0", "30000", "30000", "30"], time.time() + 40
while not one and time.time() < end:
    names = look("", view)
    tenth = next((i for i in names if i.startswith("thousand/10/")), None)
    if tenth:
        view = around(tenth)
    one = next((i for i, n in names.items() if i.startswith("box/") and "109000" in n), None)
    time.sleep(0.2)
if not one:
    wrong.append("leaf 109000 has no box")
    finish()
# others go and come, before it and behind it: below 5,000 in all, too
there, many, in_, own = set(range(12000)), 12000, set(), 9000
for step in range(25):
    if step % 5 == 4: # (few are left)
        gone = sorted(there - {own})[:max(0, len(there) - rand.choice([3000, 4200, 6500]))]
    else:
        at = rand.randrange(many)
        gone = [i for i in range(at, min(many, at + rand.randrange(3000))) if i in there and i != own]
    run = []
    for i in [*gone, None]: # (in runs)
        if run and i != run[-1] + 1:
            tell(f"f {run[0]} {run[-1]}")
            run = []
        run.append(i)
    there -= set(gone)
    more = rand.choice([0, 0, 700, 2500, 6000])
    if more:
        tell(f"m {more} 0")
        there |= set(range(many, many + more))
        many += more
    end, names = time.time() + 10, {}
    while leaves(names) != len(there) and time.time() < end:
        time.sleep(0.05)
        names = look(one)
        if one not in names:
            wrong.append(f"step {step}: no box, {leaves(names)} of {len(there)}")
        elif "109000" not in names[one]:
            wrong.append(f"step {step}: its box says {names[one]}")
        else:
            in_.add(re.sub(r"/[0-9a-f]{6,}$", "", up[one]))
    if leaves(names) != len(there):
        wrong.append(f"step {step}: {leaves(names)} of {len(there)} after 10 s")
    if "109000" not in page(one):
        wrong.append(f"step {step}: its page: {page(one)[:150]}")
    if wrong:
        finish()
if len(in_) < 4 or not any(i.startswith("type/") for i in in_):
    wrong.append(f"it was only in {sorted(in_)}")
# another in its very place: the box is not that one's
if tell(f"r {own} 555555") != "1":
    print("(malloc gave another place)", file=sys.stderr)
end = time.time() + 10
while one in look(one) and time.time() < end:
    time.sleep(0.1)
for _ in range(5):
    names = look(one)
    if one in names:
        wrong.append(f"freed, and its box says {names[one]}")
    if "gone" not in page(one):
        wrong.append(f"freed, and its page: {page(one)[:150]}")
    time.sleep(0.1)
finish()
