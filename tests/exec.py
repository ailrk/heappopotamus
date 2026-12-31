#!/usr/bin/env python3
"""exec.py HEAPPOPOTAMUS TOLD: the program starts another in its place (exec): the same pid, another
memory. What was learned of the first is true of nothing there: it is said, and an id from a page read
before is not written into the new program, though a chunk of its own is at that address now (toys/told.c,
`x`). And a script that starts the program in its place is said too. Prints what is wrong; exits 1 if anything is."""
import os, re, shutil, subprocess, sys, tempfile, time

hp, told = sys.argv[1], sys.argv[2]
T, NL = "\t", "\n"
wrong = []
d = tempfile.mkdtemp()
fifo, answers = os.path.join(d, "fifo"), os.path.join(d, "answers")
os.mkfifo(fifo)
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=d))
view = NL + T.join(["0", "0", "30000", "30000", "9", "", "150"])


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip(NL)
    return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)


said = 0


def tell(line):
    """a line to the toy, and its answer"""
    global said
    to.write(line + NL)
    to.flush()
    for _ in range(200):
        got = open(answers).read().split(NL)[:-1] if os.path.exists(answers) else []
        if len(got) > said:
            said += 1
            return got[said - 1]
        time.sleep(0.02)
    return ""


ask("hello", "3")
ask("open", T.join([told, "address", fifo, answers]))
to = open(fifo, "w")
old = tell("u 0")
time.sleep(0.3)
ask("refresh", view)
f = ask("files", old + T + "1").rstrip(NL).split(T)
spans = [[unescape(x) for x in l.split(T)] for l in unescape(f[3]).split(NL) if l] if len(f) > 3 else []
ids = [x[7] for x in spans if len(x) > 7 and x[7] and int(x[7][1:].split(".")[0], 16) == int(old, 16)]
if not ids:
    wrong.append(f"no id to write the user's age by, at {old}")
tell("x")
time.sleep(0.5)
# the new program's users, of age 7 as the old one's: until one is where the old one was
slot = -1
for i in range(400):
    if tell(f"u {i % 16}") == old:
        slot = i % 16
        break
# until the next look the map is of the program before: no page shows this one's bytes under that one's names
for asked in (["1"], ["1", "bytes"], ["1", "bytes", "panel", "f0"]):
    text = unescape(ask("files", T.join([old] + asked)).split(T)[2])
    if "started another in its place" not in text or "+0000" in text or old in text:
        wrong.append(f"asked for {asked} between an exec and the next look: {text[:120]!r}")
# paused, a refresh takes no look: it is not promised that one brings the new program, only going on does
ask("refresh", "paused" + view)
text = unescape(ask("files", T.join([old, "1"])).split(T)[2])
if "until you go on" not in text or "next refresh" in text or "+0000" in text:
    wrong.append(f"a page in a pause after an exec: {text[:120]!r}")
news = ask("refresh", view)
if "started another in its place" not in news:
    wrong.append(f"an exec is not said: {news[:200]!r}")
if "started another in its place" in ask("files", old + T + "1"):
    wrong.append("after the next look a page still says that the map is of the program before")
if ids:
    # refused wherever the new program's memory is; and where a user of its own is at the old address
    # (addresses come again when they are not randomized), that one is whole
    edit = ids[0]
    out = [unescape(x) for x in ask("edit", T.join(["write", edit, "", "x:09000000" if edit[0] != "b" else "09"])).split(T)]
    if out[0] != "0" or (slot >= 0 and tell(f"d {slot}") != "07000000"):
        wrong.append(f"an id from before an exec was written into the new program: {out[0]} {out[2:3]}" +
                     (f", its bytes {tell(f'd {slot}')}" if slot >= 0 else ""))
to.close()
p.stdin.close()
p.wait(20)

# a script that starts the program in its place, as wrappers do: said, as somebody chose a grain for the one before
# (by the PATH's shell: a sandbox's /bin/sh may be linked statically, and take no tap)
wrapper = os.path.join(d, "wrapper")
open(wrapper, "w").write(f'#!{shutil.which("sh")}\nexec {told} "$@"\n')
os.chmod(wrapper, 0o755)
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=d))
ask("hello", "3")
ask("open", T.join([wrapper, "address", fifo, answers]))
to = open(fifo, "w")
time.sleep(0.5)
# (said once the tap is in the new program: on a slow machine that may be later than the first looks)
news, end = "", time.time() + 10
while "started another in its place" not in news and time.time() < end:
    news = ask("refresh", view)
    time.sleep(0.05)
if "started another in its place" not in news:
    wrong.append(f"a wrapper's exec is not said within 10 s: {news[:160]!r}")
to.close()
p.stdin.close()
p.wait(20)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
