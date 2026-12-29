#!/usr/bin/env python3
"""ids.py HEAPPOPOTAMUS FRUITS: the id of an object's box is never another object's, however many types one goes near and
comes back to (toys/fruits.c). Prints what isn't so."""
import os, re, subprocess, sys, tempfile, time

hp, toy = sys.argv[1:3]
home = tempfile.mkdtemp()
serve = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=home, XDG_CACHE_HOME=home, XDG_CONFIG_HOME=home))
unescape = lambda s: re.sub(r"\\(.)", lambda m: {"n": "\n", "t": "\t"}.get(m[1], m[1]), s)
FAR = [0, 0, 30000, 30000, 0.1, "", 150]
wrong = []


def ask(word, body=""):
    data = body.encode()
    serve.stdin.write(f"{word}\t{len(data)}\n".encode() + data)
    serve.stdin.flush()
    return serve.stdout.read(int(serve.stdout.readline().split(b"\t")[1])).decode(errors="replace")


def look(view):
    ask("refresh", "\n" + "\t".join(map(str, view)))
    nodes, places = {}, {}
    for line in ask("index-delta", "0").split("\n"):
        f = line.split("\t")
        if f[0] == "n":
            nodes[unescape(f[1])] = (unescape(f[2]), unescape(f[-1]))
        elif f[0] == "b":
            places[unescape(f[1])] = tuple(map(float, f[2:6]))
    return nodes, places


def near(kind):
    """the boxes of its objects: id -> what stands on it"""
    until = time.time() + 20
    while time.time() < until:
        nodes, places = look(FAR)
        box = next((i for i in nodes if i.startswith("type/") and kind in i), None)
        if box:
            x, y, w, h = places[box]
            up = nodes[box][0]
            while up:
                x, y, up = x + places[up][0], y + places[up][1], nodes[up][0]
            nodes, places = look([x, y, x + w, y + h, 1200 / w, "", 150])
            found = {i: n[1] for i, n in nodes.items() if i.startswith("box/") and kind in i}
            if found:
                return found
        time.sleep(0.3)
    wrong.append(f"no boxes of {kind}")
    return {}


ask("open", f"{toy}\ttype")
seen = {}
for kind in ("apple", "brick", "coin", "drum", "apple", "coin"):
    for i, says in near(kind).items():
        if seen.setdefault(i, says) != says:
            wrong.append(f"{i} was {seen[i]}, and is {says}")
first = next((i for i in seen if "apple" in i), "")
if not wrong and "gone" not in ask("files", f"{first}\t1\tbytes\tpanel\t") and "show" not in ask("files", f"{first}\t1\tbytes\tpanel\t"):
    wrong.append("the page of a box that isn't there any more doesn't say so")
serve.stdin.close()
serve.wait(20)
print("\n".join(wrong[:5]), end="")
sys.exit(bool(wrong))
