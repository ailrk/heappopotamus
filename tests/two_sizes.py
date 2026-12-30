#!/usr/bin/env python3
"""two_sizes.py HEAPPOPOTAMUS PROGRAM: what pointers say of some isn't said of others that the same function made just as big
(tests/two_sizes.c), at no look. Prints what isn't so"""
import os, re, subprocess, sys, tempfile, time

hp, program = (os.path.abspath(a) for a in sys.argv[1:3])
T, NL = "\t", "\n"
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=dict(os.environ, XDG_STATE_HOME=tempfile.mkdtemp()))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().split(b"\t")[1])).decode(errors="replace")


ask("open", program + T + "type")
seen = []
for _ in range(5):
    time.sleep(1)
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.1", "", "150"]))
    is_ = re.search(r"\torder  x([\d,]+) ", ask("index-delta", "0"))
    seen.append(is_[1] if is_ else "none")
p.stdin.close()
p.wait(20)
if set(seen) != {"1,000"}:
    print("orders, of 1,000:", " ".join(seen), end="")
    sys.exit(1)
