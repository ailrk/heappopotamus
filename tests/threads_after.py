#!/usr/bin/env python3
"""threads_after.py HEAPPOPOTAMUS PROGRAM: PROGRAM is toys/threads_after.c: 200 threads, and once they have ended 200 others. The stacks of
all that are there have to be on the map, before and after, and no box may become another thread's: whoever chose one would be shown that. Prints what is wrong; exits 1 if anything is."""
import os, re, shutil, subprocess, sys, tempfile, time

hp, program = map(os.path.abspath, sys.argv[1:3])
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
sign = os.path.join(state, "sign")
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().decode().split(T)[1])).decode()


whose = {}  # each box: the threads it was of


def stacks():
    """the threads whose stacks are on the map, by their numbers"""
    ask("refresh", "all" + NL + T.join(["0", "0", "30000", "30000", "3", "", "100"]))
    boxes = re.findall(r"^n\t([^\t]*)\t.*\tStack: thread [^\t(]*\((\d+)\)", ask("index-delta", "0"), re.M)
    for box, tid in boxes:
        whose.setdefault(box, set()).add(tid)
    return {tid for _, tid in boxes}


def until_there(others):
    """those that `others` hasn't got, once there are 200, or after 15 s"""
    end = time.time() + 15
    while len(found := stacks() - others) < 200 and time.time() < end:
        time.sleep(0.2)
    return found


ask("open", T.join([program, "address", sign]))
first = until_there(set())
open(sign, "w").close()
then = until_there(first)
p.stdin.write(b"quit\t0\n")
p.stdin.close()
p.wait(20)
shutil.rmtree(state)
if (len(first), len(then)) != (200, 200):
    print(f"of 200 threads {len(first)} are on the map, of the 200 after them {len(then)}", end="")
    sys.exit(1)
if others := [box for box, tids in whose.items() if len(tids) > 1]:
    print(f"{len(others)} boxes were one thread's and then another's, such as {others[0]}", end="")
    sys.exit(1)
