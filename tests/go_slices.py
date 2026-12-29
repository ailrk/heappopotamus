#!/usr/bin/env python3
"""go_slices.py HEAPPOPOTAMUS SLICES: what an array of Go's says of itself (toys/go/slices.go): what is in it, and how much of it is
used, as the slice that leads to it says now. Prints what is wrong."""
import os, re, subprocess, sys, tempfile, time

hp, program = sys.argv[1:3]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
unescape = lambda t: re.sub(r"\\(.)", lambda m: {"t": T, "n": NL}.get(m[1], m[1]), t)
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state, XDG_CACHE_HOME=state))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().decode().split(T)[1])).decode(errors="replace")


def first(kind):
    """what the first of a type says of itself"""
    back = ask("files", T.join([f"type/{kind}", "1", "bytes", "panel", ""])).rstrip(NL).split(T)
    return unescape(back[2]).split(NL)[0] if len(back) > 2 else ""


ask("open", f"{program}\ttype")
MEANT = {":[]*main.Seat": '1 used of 4: [Seat "seat-0"]  ', "main:[]main.Small": "150 used of 200: [0, 1, 2, ...]  ", "main:[]main.Half": "0 used of 100: []  ",
         "main:[]main.Point": "[Point {1.0, 2.0}, Point {3.5, 4.0}]  "}
end = time.time() + 20
said = {}
while time.time() < end and not all(said.get(k, "").startswith(v) for k, v in MEANT.items()):
    time.sleep(0.3)
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.1", "", "150"]))
    said = {k: first(k) for k in MEANT}
wrong = [f"{k}: {said.get(k)!r}, not {v!r}" for k, v in MEANT.items() if not said.get(k, "").startswith(v)]
# one that is appended to, without another look: it is counted as it is now
many = []
for _ in range(3):
    many.append(int((re.match(r"(\d+) used of 500: ", first("main:[]main.Mark")) or [0, 0])[1]))
    time.sleep(0.4)
if not 2 <= many[0] < many[1] < many[2]:
    wrong.append(f"one that is appended to: {many} used, {first('main:[]main.Mark')!r}")
p.stdin.close()
p.wait(20)
print("; ".join(wrong), end="")
