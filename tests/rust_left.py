#!/usr/bin/env python3
"""rust_left.py HP all|true PROGRAM...: toys/left.rs says itself what is left in each of its lists; what heappopotamus says of
them has to be that. all: of each list; true: of some it may say only that there is room, or nothing (an optimized program keeps
variables in registers). Where the program writes `?`, two of its variables contradict each other: there no number may be said
but the right one. Prints what differs"""
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

hp, how, programs = sys.argv[1], sys.argv[2], sys.argv[3:]


def values(program, name):
    name, _, field = name.partition(".")  # (or one field of each)
    out = subprocess.run([hp, "index", "--after", "700", "--values", name, program], capture_output=True, text=True, errors="replace").stdout
    if name.startswith("RcInner<") and "\nvalue\t" not in "\n" + out:  # (as older ones call it)
        return values(program, "RcBox" + name[7:] + "." + field)
    if name.endswith("[]") or field:  # (one of a row is a field of it)
        each = [line.split("\t")[2] for line in out.split("\n") if line.startswith("field\t" + field)]
        return [", ".join(each)] if each else []
    return [line.split("\t")[1].replace("\\", "").strip('{}"') for line in out.split("\n") if line.startswith("value\t")]


for program in programs:
    run = subprocess.Popen([program], stdout=subprocess.PIPE, text=True)
    truth = []
    for line in run.stdout:
        if line == "there\n":
            break
        truth.append(line.rstrip("\n").split("\t"))
    run.kill()
    run.wait()
    if len(truth) < 17:
        print(f"{program}: it says only {len(truth)} lists")
    with ThreadPoolExecutor(4) as four:
        said = list(four.map(lambda t: values(program, t[0]), truth))
        room = list(four.map(lambda t: values(program, "room for " + t[0]), truth))
    for (name, want), got, only_room in zip(truth, said, room):
        unsure = want.startswith("?")
        right = [want] if name in ("Words", "char[]") or "." in name else want.lstrip("? ").split()
        if got and got != right:
            print(f"{program}: {name}: {got}, and there are {right}")
        elif not got and not only_room and how == "all":
            print(f"{program}: {name}: nothing is said of it")
        elif not got and not unsure and how == "all":
            print(f"{program}: {name}: only {only_room}, and there are {right}")
