#!/usr/bin/env python3
"""held_beside.py HEAPPOPOTAMUS TOY: what a thread holds from its stack is held, and what is lost is not held by what malloc has free,
also where the kernel has made one mapping of that stack and of what malloc has beside it (toys/held_beside.c, toys/held_gaps.c).
Prints what is wrong; exits 1 if anything is, 3 if the toy found no place beside."""
import os, re, subprocess, sys, tempfile, time

hp, toy = sys.argv[1], sys.argv[2]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=state))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip(NL)
    return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")


ask("hello", "3")
ask("open", toy + T + "site")
log = os.path.join(state, "heappopotamus", os.path.basename(toy) + ".log")
said = ""
for _ in range(200):
    time.sleep(0.05)
    said = open(log).read() if os.path.exists(log) else ""
    if "ready" in said or "no room" in said:
        break
time.sleep(0.5)
ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
names = {f[1]: f[7] for f in (l.split(T) for l in ask("index-delta", "0").split(NL)) if f[0] == "n" and len(f) > 7}
p.stdin.close()
p.wait(20)
if "no room" in said:
    sys.exit(3)
wrong = []
for site, why in [("beside_heap_new", "below a thread's heap"), ("beside_big_new", "above a big block"),
                  ("behind_guard_new", "above a page that can't be read"), ("beside_gaps_new", "above malloc's main heap")]:
    name = names.get("site-" + site)
    if name is not None and ("300 chunks" not in name or "pointed" in name):
        wrong.append(f"held from a stack {why}: '{name}'")
# (of a table that was freed malloc may give out a part again, whose old words then hold some)
for site, count, least in [("dropped_new", 500, 500), ("lost_between_new", 12000, 11000), ("lost_at_end_new", 12000, 11900)]:
    name = names.get("site-" + site)
    told = re.search(r"([\d,]+) not pointed to", name or "")
    if name is not None and not name.endswith("none pointed to") and (not told or int(told[1].replace(",", "")) < least):
        wrong.append(f"of {count} lost, whose addresses stand in what malloc has free: '{name}'")
sites = sum(bool(re.match(r"site-\w+_new$", s)) for s in names)
if sites < 3:
    wrong.append(f"{sites} sites are on the map")
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
