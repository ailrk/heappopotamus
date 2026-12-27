#!/usr/bin/env python3
"""real.py HEAPPOPOTAMUS TOY-REAL: what is typed for a field is read by what the field is (toys/real.c): 600 and -3
into a double and a float are those numbers, not a whole number's bits; 1.5 into an int is refused; what does not
fit is; and the undo puts back what was there. Read off the program itself. Prints what is wrong; exits 1 if
anything is."""
import os, re, subprocess, sys, tempfile, time

hp, toy = sys.argv[1], sys.argv[2]
T, NL = "\t", "\n"
wrong = []
d = tempfile.mkdtemp()
out = os.path.join(d, "out")
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=d))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip(NL)
    return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)


def escape(s):
    return s.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")


def fields():
    """a field's place in the struct: its note, the id to write it by"""
    f = ask("files", chunk + T + "1").rstrip(NL).split(T)
    got = {}
    for line in unescape(f[3]).split(NL):
        x = [unescape(y) for y in line.split(T)]
        if len(x) > 7 and x[7] and x[4] not in got:
            got[x[4]] = (x[5], x[7])
    return got


def write(edit, text):
    r = [unescape(x) for x in ask("edit", T.join(["write", escape(edit), "", escape(text)])).split(T)]
    return r[0], r[1].split(T) if len(r) > 1 and r[1] else [], r[2] if len(r) > 2 else ""


def has(k):
    """what the program itself has there"""
    time.sleep(0.15)
    return open(out).readline().split()[k]


ask("hello", "3")
ask("open", T.join([toy, "address", out]))
time.sleep(0.8)
ask("refresh", NL + T.join(["0", "0", "30000", "30000", "9", "", "150"]))
index = [line.split(T) for line in ask("index-delta", "0").split(NL)]
chunk = next((f[1] for f in index if f[0] == "n" and len(f) > 7 and f[3] == "chunk" and "acct" in f[7]), "")
if not chunk:
    wrong.append("no chunk of the toy's struct")
else:
    # field, its place in what the program says, typed, what it must be (None: refused)
    for key, k, typed, want in [("f0", 0, "600", "600"), ("f0", 0, "-3", "-3"), ("f0", 0, "1e3", "1000"), ("f0", 0, "0.1", "0.10000000000000001"),
                                ("f8", 1, "600", "600"), ("f8", 1, "-0.25", "-0.25"), ("f8", 1, "1e300", None),
                                ("fc", 2, "-12", "-12"), ("fc", 2, "1.5", None), ("fc", 2, "1e3", None), ("fc", 2, "5000000000", None),
                                ("f10", 3, "-5", "-5"), ("f10", 3, "2.5", None),
                                ("f18", 4, "8", "8"), ("f0", 0, "six", None)]:
        note, edit = fields().get(key, ("", ""))
        before = has(k)
        done, undo, message = write(edit, typed)
        after = has(k)
        if want is None:
            if done != "0" or after != before or not message:
                wrong.append(f"{typed} into {note!r}: {done} {message!r}, it was {before} and is {after}")
            continue
        if done != "1" or after != want:
            wrong.append(f"{typed} into {note!r}: {done} {message!r}, the program has {after}")
        elif len(undo) == 4 and (write(undo[1], undo[3])[0] != "1" or has(k) != before):
            wrong.append(f"{typed} into {note!r} undone: the program has {has(k)}, it was {before}")
p.stdin.close()
p.wait(20)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
