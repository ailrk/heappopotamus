#!/usr/bin/env python3
"""turnover.py HEAPPOPOTAMUS PROGRAM: objects that are replaced all the time (tests/turnover.cc) are all of their type, also those that no
pointer leads to at that moment: one that is just as big as its type doesn't only begin with it. Prints what is wrong"""
import os, re, subprocess, sys, tempfile, time

hp, program = sys.argv[1:]
T, NL = "\t", "\n"
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=dict(os.environ, XDG_STATE_HOME=tempfile.mkdtemp()))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().decode().split(T)[1])).decode(errors="replace")


ask("open", os.path.abspath(program) + T + "type")
time.sleep(2)
wrong = []
for _ in range(5):
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "1", "", ""]))
    time.sleep(0.5)
    names = [f[7] for f in (l.split(T) for l in ask("index-delta", "0").split(NL)) if f[0] == "n" and len(f) > 7]
    orders = [n for n in names if re.match(r"(begins with )?Order  x", n)]
    # (one is between its end and the next one's beginning)
    if len(orders) != 1 or not re.match(r"Order  x2,(500|499) ", orders[0]):
        wrong.append(str(orders))
p.stdin.close()
p.wait(20)
print("; ".join(dict.fromkeys(wrong)), end="")
sys.exit(1 if wrong else 0)
