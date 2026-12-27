#!/usr/bin/env python3
"""grains.py HEAPPOPOTAMUS PROGRAM [CHANGES [SEED]]: the grain and the selection changed many times at
random (a chunk, a bucket, a site, a region, the program, nothing; `site`, `address`, `shape`, `type`), the map
asked for after each, then `quit`. Every answer must come, and heappopotamus must end with 0 and nothing
on its stderr about memory: under the sanitizers (just test), a leak of what was made for a grain or a
selection, or a use of what the next one dropped, ends it otherwise. Prints what is wrong; exits 1 if
anything is."""
import os, random, subprocess, sys, tempfile, time

hp, program = sys.argv[1], sys.argv[2]
changes = int(sys.argv[3]) if len(sys.argv) > 3 else 100
rng = random.Random(int(sys.argv[4]) if len(sys.argv) > 4 else 1)
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
errors = os.path.join(state, "stderr")
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(errors, "w"),
                     env=dict(os.environ, XDG_STATE_HOME=state))
wrong = []


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip(NL)
    if not head:
        raise EOFError(word)
    return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")


def view(sel):
    """what the window shows: far out or near, somewhere, with `sel` selected"""
    scale = rng.choice(["0.02", "0.3", "3"])
    x, y = rng.uniform(0, 4000), rng.uniform(0, 4000)
    span = 1400 / float(scale)
    return NL + T.join([f"{x:.1f}", f"{y:.1f}", f"{x + span:.1f}", f"{y + span:.1f}", scale, sel, "150"])


try:
    ask("hello", "3")
    ask("open", program + T)
    time.sleep(1)
    ids = ["", "."]
    for n in range(changes):
        sel = rng.choice(ids)
        ask("refresh", view(sel))
        if rng.random() < 0.6:
            ask("grain", rng.choice(["site", "address", "shape", "type"]))
            ask("refresh", view(sel if rng.random() < 0.5 else ""))
        index = ask("index-delta", "0")
        # what there is to select next: some of every kind of node
        nodes = [line.split(T)[1] for line in index.split(NL) if line.startswith("n" + T)]
        if nodes:
            ids = ["", "."] + rng.sample(nodes, min(len(nodes), 40))
    p.stdin.write(b"quit\t0\n")  # it ends the talk: an answer may not come
    p.stdin.flush()
except (EOFError, BrokenPipeError, ValueError, IndexError) as e:
    wrong.append(f"heappopotamus stopped answering ({type(e).__name__}: {e})")
p.stdin.close()
try:
    code = p.wait(30)
except subprocess.TimeoutExpired:
    p.kill()
    code = "none (it did not end)"
said = open(errors).read()
if code != 0:
    wrong.append(f"it ended with {code}")
for line in said.split(NL):
    if "Sanitizer" in line or "leaked" in line or "runtime error" in line:
        wrong.append(line.strip()[:160])
        break
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
