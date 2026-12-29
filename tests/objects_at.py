#!/usr/bin/env python3
"""objects_at.py HEAPPOPOTAMUS NAME PLUGIN WHAT TIMES PROGRAM...: whose an address is, asked of a runtime for each word of each
type's first objects, against what its table says of them (tests/at_rt.h), in a program that stands still. NAME: the plugin's
name, PLUGIN: tests/python_rt.c, tests/ghc_rt.c or for any other tests/at_any_rt.c, built. WHAT, TIMES: a type and how many of it there are once all is made.
Prints what is wrong; exits 1 if anything is."""
import os, shutil, subprocess, sys, tempfile, time

hp, name, plugin, what, times = sys.argv[1:6]
program = sys.argv[6:]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
os.makedirs(state + "/runtimes")
shutil.copy(plugin, f"{state}/runtimes/{name}.so")
told, wrong = state + "/told", []
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=state, HEAPPOPOTAMUS_RUNTIMES=state + "/runtimes", AT_TOLD=told, PY_TOLD=told, PY_AT="1",
                              HS_TOLD=told, HS_AT="1", PYTHONDONTWRITEBYTECODE="1"))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    p.stdout.read(int(p.stdout.readline().split(b"\t")[1]))


ask("open", T.join([program[0], "", *program[1:]]) if len(program) > 1 else program[0] + T + "type")
types, asked, off, front, moved, gone = {}, {}, [], 0, set(), 0
until = time.time() + 120
while time.time() < until:
    time.sleep(0.5)
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "2", "", "150"]))
    if not os.path.exists(told):
        continue
    before, types, asked, off, moved = types, {}, {}, [], set()
    for line in open(told, errors="replace"):
        f = line.rstrip(NL).split(T)
        if f[0] == "T":
            types[f[1]] = int(f[3 if name == "ghc" else 2])
        elif f[0] == "A":  # objects, addresses; of how many a field was told, how many were nobody's, how many wrong
            asked[f[1]] = [int(n) for n in f[2:]]
        elif f[0] == "X":
            off.append(line.rstrip(NL))
        elif f[0] == "Z":
            front, _, gone = (int(n) for n in f[1:])
        elif f[0] == "M":  # a collection came between: of these nothing is known
            moved.add(f[1])
    if types.get(what, 0) >= int(times) and types == before and len(moved) <= len(asked) // 5:
        break
p.stdin.write(b"quit\t0\n")
p.stdin.close()
p.wait(20)
shutil.rmtree(state, ignore_errors=True)
if types.get(what, 0) < int(times):
    wrong.append(f"{what}: {types.get(what)} of them, not {times}")
if gone > sum(a[1] for a in asked.values()) // 50:
    wrong.append(f"too many went meanwhile: {gone}")
off = [x for x in off if x.split(T)[1] not in moved]
if len(moved) > len(asked) // 5:
    wrong.append(f"never still: {len(moved)} types were moved while they were asked for")
if off:
    wrong.append(f"{sum(a[4] for a in asked.values())} answers are wrong: {off[:6]}")
sums = [sum(a[i] for a in asked.values()) for i in range(5)]
if len(asked) < 10 or sums[1] < (200 if "AT_TYPES" in os.environ else 1000) or not sums[2]:
    wrong.append(f"too little was asked: {len(asked)} types, {sums}")
if (front > 50) != (name == "python"):  # (its collector's header stands before an object)
    wrong.append(f"what is kept before an object is the object's: {front}")
if "-v" in os.environ.get("OBJECTS_AT", ""):
    print(len(asked), "types; objects, addresses, with a field, nobody's, wrong:", sums, "with something before them:", front, "gone:", gone)
print("; ".join(wrong)[:4000], end="")
sys.exit(1 if wrong else 0)
