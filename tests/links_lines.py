#!/usr/bin/env python3
"""links_lines.py HEAPPOPOTAMUS NAMED PROGRAM [ARG...]: where a runtime says the lines that made its objects: each line's box is that line
(`is`), and the line leads to it (`where`); the files are said without `.` and `..`, and what is no file isn't said to be one. NAMED: such
an address there must be, `END-OF-PATH:LINE`. By type, no box that has objects is said to have none alive. Prints what isn't so"""
import os, re, subprocess, sys, tempfile, time

hp, named, *program = sys.argv[1:]
T, NL = "\t", "\n"
wrong = []
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=dict(os.environ, XDG_STATE_HOME=tempfile.mkdtemp()))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().split(b"\t")[1])).decode(errors="replace").split(NL)


def odd(path):
    return "<" in path or path.startswith("./") or {".", ".."} & set(path.split("/"))


ask("open", T.join([program[0], "site"] + program[1:]))
lines, files = [], []
for _ in range(20):
    time.sleep(0.7)
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "2", "", "150"]))
    lines = [f for f in (l.split(T) for l in ask("index-delta", "0")) if f[0] == "n" and f[1].startswith("line/")]
    files = ask("paths", "5000")[1:]
    if lines and files:
        break
said = []
for f in lines:
    is_ = ask("is", f[1])[0].split(T)
    if is_[0] != "file":
        if "<" not in f[7] or is_ != ["none", "this code is in no file"]:
            wrong.append(f"{f[7]}: {is_}")
        continue
    said.append(f"{is_[1]}:{is_[2]}")
    if odd(is_[1]) or is_[1] not in files:
        wrong.append(f"{f[7]}: the file {is_[1]}")
    if f[1] not in [r.split(T)[2] for r in ask("where", "500" + NL + T.join(is_))[1:] if r.startswith("at" + T)]:
        wrong.append(f"{f[7]}: {is_} doesn't lead there")
wrong += [f"among the files: {f}" for f in files if odd(f)]
if not any(s.endswith(named) for s in said):
    wrong.append(f"nothing at {named}: {said[:5]}")
ask("grain", "type")
types = []
for _ in range(20):
    time.sleep(0.7)
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "2", "", "150"]))
    types = [f for f in (l.split(T) for l in ask("index-delta", "0")) if f[0] == "n" and f[1].startswith("type/")]
    if len(types) > 3:
        break
for f in types:
    is_ = ask("is", f[1])[0]
    if "alive" in is_ or not is_.startswith(("file" + T, "none" + T)):
        wrong.append(f"{f[7]}: {is_}")
if len(types) < 4:
    wrong.append(f"by type only {len(types)} boxes")
p.stdin.close()
p.wait(20)
print("; ".join(wrong)[:900], end="")
sys.exit(1 if wrong else 0)
