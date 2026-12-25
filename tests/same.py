#!/usr/bin/env python3
"""same.py OLD NEW PROGRAM [ARG...]: two builds of heappopotamus asked the same things of the same
program say the same, byte for byte (the pid, the nodes' hashes and when
chunks were born aside). For a change that should change nothing: code moved,
not behaviour. The program is started without ASLR and must come to rest (toys/still.c), or two runs of
ONE build differ: OLD is run twice, and what differs between those is left out (past one line in a
hundred, no verdict is given: a toy that never rests).

The talk: by address and by site; far out, then close on a bucket (its chunks shown, their texts asked
for), closer, a pause with the view moved in it, the pause ended, far out again. After each step the
whole index. Prints the first lines that differ; exits 1 if any do."""
import re, subprocess, sys, time

import atexit, os, shutil, tempfile

program = sys.argv[3:]
# each build copied, with what is beside it (the tap, the runtimes), to a path as long as the other's:
# the tap's path is in the program's environment, and a longer one moves its stack
aside = tempfile.mkdtemp()
atexit.register(shutil.rmtree, aside, True)
builds = []
for name, hp in (("old", sys.argv[1]), ("new", sys.argv[2])):
    shutil.copytree(os.path.dirname(os.path.realpath(hp)), os.path.join(aside, name), symlinks=True,
                    ignore=shutil.ignore_patterns("toy*", "hs", "ml", "erlang", "*.o"))
    builds.append(os.path.join(aside, name, os.path.basename(hp)))
old, new = builds
os.environ["XDG_STATE_HOME"] = aside  # the programs' logs: with the rest, not among the user's own
T, NL = "\t", "\n"

def talk(hp, grain):
    p = subprocess.Popen(["setarch", "-R", hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.DEVNULL)

    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        head = p.stdout.readline().decode().rstrip(NL)
        return head.split(T)[0] + NL + p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

    said = []

    def whole(step):
        ix = ask("index-delta", "0")
        said.append(f"==== {grain or 'address'}: {step}")
        # the answer's word and the version line aside; a node's hash too, which has when its chunks
        # were born in it and so is another every run
        recs = [l.split(T) for l in ix.split(NL)[2:] if l]
        said.extend(sorted(T.join(f[:4] + ["-"] + f[5:] if f[0] == "n" else f) for f in recs))
        return ix.split(NL)

    def view(x0, y0, x1, y1, scale, flags=""):
        body = flags + NL + T.join(str(v) for v in (x0, y0, x1, y1, scale, "", 150))
        changed = ask("refresh", body).split(NL)[1].split(T)[0]
        said.append(f"==== {grain or 'address'}: refresh [{flags}] says CHANGED {changed}")

    ask("hello", "3")
    said.append(ask("open", T.join([program[0], grain] + program[1:])))
    time.sleep(1.5)  # it comes to rest
    far = (0, 0, 60000, 60000, 0.02)
    view(*far)
    ix = whole("far")
    box = {l.split(T)[1]: [float(v) for v in l.split(T)[2:6]] for l in ix if l.startswith("b" + T)}
    parent = {l.split(T)[1]: l.split(T)[2] for l in ix if l.startswith("n" + T)}

    def place(i):  # boxes are relative to their parent's
        x = y = 0.0
        while i in box:
            x, y, i = x + box[i][0], y + box[i][1], parent.get(i, "")
        return x, y

    buckets = sorted(i for i in box if "/" in i)
    if buckets:
        b = buckets[len(buckets) // 2]
        (x, y), (w, h) = place(b), box[b][2:4]
        near = (x - 100, y - 100, x + w + 100, y + h + 100)
        for scale in (2.0, 8.0):
            view(*near, scale)
            view(*near, scale)
            ix = whole(f"close on {b}, scale {scale}")
        shown = sorted(l.split(T)[1] for l in ix if l.startswith("n" + T) and l.split(T)[2] == b)[:40]
        said.append(f"==== {grain or 'address'}: texts")
        said.append(ask("files", NL.join([b] + shown)))
        if shown:
            said.append(ask("files", shown[0] + T + "1"))  # a page of its bytes
        view(*near, 8.0, "paused")
        other = buckets[len(buckets) // 3]
        (x, y), (w, h) = place(other), box[other][2:4]
        view(x - 100, y - 100, x + w + 100, y + h + 100, 8.0, "paused")
        whole(f"paused, close on {other}")
        view(*far)
        whole("the pause ended, far")
    p.stdin.close()
    p.wait(20)
    text = re.sub(r"\(pid \d+", "(pid N", NL.join(said))
    return re.sub(r"born \d+\.\d+s", "born Ts", text).split(NL)  # when it was born: another every run

def differ(a, b):
    return [i for i in range(max(len(a), len(b))) if i >= len(a) or i >= len(b) or a[i] != b[i]]

wrong = 0
for grain in ("", "site"):
    name = grain or "address"
    # a program not quite at rest (a collector's own time) is asked again: thrice at most, and one
    # clean answer is enough, since what a change broke differs every time
    for attempt in range(3):
        first, again, now = talk(old, grain), talk(old, grain), talk(new, grain)
        unsteady = set(differ(first, again))
        at = [i for i in differ(first, now) if i not in unsteady]
        if not at or len(unsteady) * 100 > len(first):
            break
    if len(unsteady) * 100 > len(first):
        print(f"{name}: not at rest ({len(unsteady)} of {len(first)} lines differ between two runs of OLD): no verdict")
        continue
    print(f"{name}: {len(first)} lines, {len(at)} differ" + (f" ({len(unsteady)} unsteady, left out)" if unsteady else ""))
    for i in at[:5]:
        print("  old: " + (first[i] if i < len(first) else "(none)")[:300])
        print("  new: " + (now[i] if i < len(now) else "(none)")[:300])
    wrong += len(at)
sys.exit(1 if wrong else 0)
