#!/usr/bin/env python3
"""py_edit.py HEAPPOPOTAMUS PYTHON: a Python heap is read once for several questions (runtimes/python.c, py_moment), and what is
changed on a page is seen at once all the same: a long text's first letter is written by address, between two looks at the
object that has it in a field. Prints what is wrong; exits 1 if anything is."""
import os, re, shutil, subprocess, sys, tempfile, time

hp, python = sys.argv[1:3]
T, NL = "\t", "\n"
folder = tempfile.mkdtemp()
with open(folder + "/bag.py", "w") as f:
    f.write("import time\nclass Bag:\n    def __init__(self, text):\n        self.text = text\n\n"
            "bag = Bag('A' * 2500000)\nwhile True: time.sleep(1)\n")
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=folder))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().split(b"\t")[1])).decode(errors="replace")


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)


def look(box=("0", "0", "30000", "30000")):
    ask("refresh", NL + T.join([*box, "20", "", "150"]))
    time.sleep(0.3)
    return [l.split(T) for l in ask("index-delta", "0").split(NL)]


def page(*of):
    """its lines, and its spans"""
    f = ask("files", T.join(of)).rstrip(NL).split(T)
    spans = [[unescape(x) for x in l.split(T)] for l in unescape(f[3]).split(NL) if l] if len(f) > 3 else []
    return unescape(f[2]).split(NL) if len(f) > 2 else [], spans


def letter():
    """the first one, as the object's row says it"""
    return "".join(re.findall(r'"(.)AAAAA', NL.join(page("type/__main__.Bag", "1", "values")[0])))[:1]


def text_byte():
    """what the first letter is written by: big blocks are together, in a box of their own"""
    box = ("0", "0", "30000", "30000")
    for _ in range(40):
        index = look(box)
        at = [f[2:6] for f in index if f[0] == "b" and f[1] == "mmapped"]
        if at:
            x, y, w, h = map(float, at[0])
            box = tuple(map(str, (x, y, x + w, y + h)))
        for id in (f[1] for f in index if f[0] == "a" and f[2] == "pages"):
            lines, spans = page(id, "1")
            cells = [s for s in spans if len(s) > 7 and s[7].startswith("b") and lines[int(s[0]) - 1][int(s[1]) - 1 :][:2] == "41"]
            if len(cells) >= 16:
                return cells[0][7]
    return ""


wrong = ""
ask("open", T.join([python, "address", folder + "/bag.py"]))
edit = text_byte()
ask("grain", "type")
before = ""
for _ in range(40):
    look()
    before = letter()
    if before:
        break
if not edit or before != "A":
    wrong = f"nothing to write, or not seen: {edit!r}, {before!r}"
else:
    letter()  # (so that there is a reading of just now)
    done = ask("edit", T.join(["write", edit, "", "5a"]))
    after = letter()
    if not done.startswith("1") or after != "Z":
        wrong = f"written Z ({done[:80]!r}), and it says {after!r}"
p.stdin.write(b"quit\t0\n")
p.stdin.close()
p.wait(20)
shutil.rmtree(folder, ignore_errors=True)
print(wrong, end="")
sys.exit(1 if wrong else 0)
