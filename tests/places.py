#!/usr/bin/env python3
"""places.py HEAPPOPOTAMUS PLACES [SESSIONS.PY]: the elements of an array in C or Rust are known by their places for as long as its block is there, whatever
stands in them, and are others once that was freed (toys/places.c, toys/places.rs); in Python, of what changes nearly everything about itself nobody can
tell, and its page says so and shows what is there. Prints what isn't so."""
import os, re, subprocess, sys, tempfile, time

hp, toy, *python = sys.argv[1:]
unescape = lambda s: re.sub(r"\\(.)", lambda m: {"n": "\n", "t": "\t"}.get(m[1], m[1]), s)
wrong = []


class Near:
    def __init__(self, kind, *program):
        home = tempfile.mkdtemp()
        self.kind = kind
        self.serve = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                      env=dict(os.environ, XDG_STATE_HOME=home, XDG_CACHE_HOME=home, XDG_CONFIG_HOME=home))
        self.ask("open", "\t".join([program[0], "type", *program[1:]]))
        until = time.time() + 30
        while time.time() < until:
            nodes, places = self.look([0, 0, 30000, 30000, 0.1, "", 150])
            box = next((i for i in nodes if i.startswith("type/") and kind in i), None)
            if box:
                break
            time.sleep(0.3)
        x, y, w, h = places[box]
        up = nodes[box][0]
        while up:
            x, y, up = x + places[up][0], y + places[up][1], nodes[up][0]
        self.view = [x, y, x + w, y + h, 1200 / w, "", 150]

    def ask(self, word, body=""):
        data = body.encode()
        self.serve.stdin.write(f"{word}\t{len(data)}\n".encode() + data)
        self.serve.stdin.flush()
        return self.serve.stdout.read(int(self.serve.stdout.readline().split(b"\t")[1])).decode(errors="replace")

    def look(self, view):
        self.ask("refresh", "\n" + "\t".join(map(str, view)))
        nodes, places = {}, {}
        for line in self.ask("index-delta", "0").split("\n"):
            f = line.split("\t")
            if f[0] == "n":
                nodes[unescape(f[1])] = (unescape(f[2]), unescape(f[-1]))
            elif f[0] == "b":
                places[unescape(f[1])] = tuple(map(float, f[2:6]))
        return nodes, places

    def boxes(self):
        return {i: n[1] for i, n in self.look(self.view)[0].items() if i.startswith("box/")}

    def page(self, box):
        return unescape(self.ask("files", f"{box}\t1\tbytes\tpanel\t"))

    def end(self):
        self.serve.stdin.close()
        self.serve.wait(20)


UNSURE, GONE = "whether it is still the same one can't be told", "this one is gone"
for mode in ("moves", "again", "gap"):
    near = Near("article", toy, mode)
    first = near.boxes()
    one = sorted(first)[len(first) // 2]
    pages = []
    for _ in range(4):
        time.sleep(1)
        now = near.boxes()
        pages.append(near.page(one))
    stay = len(set(first) & set(now))
    if len(first) < 290:
        wrong.append(f"{mode}: {len(first)} boxes for 300")
    elif mode == "again":
        if stay:
            wrong.append(f"{mode}: {stay} of a block that was freed are taken for those of the next one")
        if GONE not in pages[-1]:
            wrong.append(f"{mode}: the page of one that is gone: {pages[-1][:200]}")
    else:
        if stay < len(first) - 20: # (a Vec gets shorter by those that are taken out)
            wrong.append(f"{mode}: of {len(first)} boxes {stay} are still there, though the array is")
        if any(GONE in p or UNSURE in p or "number" not in p for p in pages):
            wrong.append(f"{mode}: the page of one that is there: {pages[-1][:200]}")
    near.end()

if python:
    near = Near(".Session", "python3", python[0])
    first = near.boxes()
    one = sorted(first)[len(first) // 2]
    for _ in range(4):
        time.sleep(1)
        now = near.boxes()
        page = near.page(one)
        if UNSURE not in page or "number" not in page:
            wrong.append(f"Python: the page of one that changes all the time: {page[:250]}")
    if len(first) < 290 or len(set(first) & set(now)) < 290:
        wrong.append(f"Python: of {len(first)} boxes {len(set(first) & set(now))} are still there")
    near.end()
print("\n".join(wrong[:6]), end="")
sys.exit(bool(wrong))
