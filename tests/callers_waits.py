#!/usr/bin/env python3
"""callers_waits.py HEAPPOPOTAMUS PROGRAM LIBRARY [WAY...]: toys/callers_waits.c, each of its ways run to its end under the tap, and the map read meanwhile. Prints what is
wrong: what the program says of itself, or that it didn't come to its end."""
import glob, os, re, shutil, subprocess, sys, tempfile, time

hp, program, library, *ways = sys.argv[1:]
T, NL = "\t", "\n"
# (another file of it: the one that allocates is never unloaded)
other = os.path.join(tempfile.mkdtemp(), "other.so")
shutil.copy(os.environ.get("OTHER", library), other)


def run(way):
    state = tempfile.mkdtemp()
    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=state))

    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        head = p.stdout.readline().decode().rstrip(NL)
        return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

    def said():
        return "".join(open(f, errors="replace").read() for f in glob.glob(state + "/heappopotamus/*.log"))

    ask("hello", "3")
    ask("open", T.join([program, "site", library, way, other]))
    end = time.time() + 150
    gone = 0
    while time.time() < end and not re.search(r"^(done|wrong)", said(), re.M) and gone < 10:
        gone += "ended" in ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
        time.sleep(0.2)
    text = said()
    p.stdin.close()
    p.wait(20)
    wrong = [line for line in text.split(NL) if line.startswith("wrong")]
    if wrong or "done" not in text:
        print(f"{way}: {'; '.join(wrong) or 'it did not come to its end: ' + repr(text[-200:])}", end=" ")


for way in ways or ["forks", "locks", "opens", "reuse", "stack", "children"]:
    run(way)
