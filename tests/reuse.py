#!/usr/bin/env python3
"""reuse.py HEAPPOPOTAMUS TOLD: a write, or its undo, meant for a chunk that the program has freed since
does not go into the chunk it got at the same address (toys/told.c does what it is told: a user of age 7,
freed, another of zeros in its place). Prints what is wrong; exits 1 if anything is."""
import os, re, signal, subprocess, sys, tempfile, time

hp, told = sys.argv[1], sys.argv[2]
T, NL = "\t", "\n"
wrong = []
d = tempfile.mkdtemp()
fifo, answers = os.path.join(d, "fifo"), os.path.join(d, "answers")
os.mkfifo(fifo)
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


def write(edit, text):
    """done ("1" or "0"), the undo's fields, the message"""
    f = [unescape(x) for x in ask("edit", T.join(["write", escape(edit), "", escape(text)])).split(T)]
    return f[0], f[1].split(T) if len(f) > 1 and f[1] else [], f[2] if len(f) > 2 else ""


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


def look():
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "9", "", "150"]))


def age_of(addr):
    """the span of the chunk's first field (its age), with the id to write it by"""
    look()
    f = ask("files", addr + T + "1").rstrip(NL).split(T)
    spans = [[unescape(x) for x in l.split(T)] for l in unescape(f[3]).split(NL) if l] if len(f) > 3 else []
    ids = [x[7] for x in spans if len(x) > 7 and x[7] and int(x[7][1:].split(".")[0], 16) == int(addr, 16)]
    return ids[0] if ids else ""


ask("hello", "3")
ask("open", T.join([told, "address", fifo, answers]))
to = open(fifo, "w")
first = tell("u 0")
time.sleep(0.3)
edit = age_of(first)
if os.environ.get("REUSE_SHOW"):
    print("id:", edit)
if not edit:
    wrong.append(f"no id to write the user's age by, at {first}")
else:
    # a number that does not fit the field is refused, not written as another (its age is an int)
    if re.match(r"[fnr][0-9a-f]+\.[0-9a-f]{8}(@|~|$)", edit):
        for text in ["-3000000000", "4294967296", "99999999999999999999"]:
            done, _, message = write(edit, text)
            if done != "0" or tell("d 0") != "07000000":
                wrong.append(f"{text} into an int: {done} {message!r}, its bytes {tell('d 0')}")
        done, undo, message = write(edit, "-3")
        if done != "1" or tell("d 0") != "fdffffff":
            wrong.append(f"-3 into an int: {done} {message!r}, its bytes {tell('d 0')}")
        elif len(undo) == 4:
            write(undo[1], undo[3])
    done, undo, message = write(edit, "x:00000000" if edit[0] != "b" else "00")
    if done != "1" or len(undo) != 4 or tell("d 0")[:2] != "00":
        wrong.append(f"the age was not written: {done} {message!r}, undo {undo}")
    # freed, and another user in its place: of zeros, as the first is now
    tell("f 0")
    second = tell("z 1")
    if second != first:
        print(f"not tried: the second user is at {second}, not where the first was ({first})", end="")
        sys.exit(0)
    # the undo, at once (the events of the free and the new one may not have been read yet): refused
    if len(undo) == 4:
        done, _, message = write(undo[1], undo[3])
        if done != "0" or "gone" not in message or tell("d 1") != "00000000":
            wrong.append(f"the undo went into another chunk: {done} {message!r}, its first bytes {tell('d 1')}")
    # a write from the page as it was read before: refused too
    done, _, message = write(edit.replace(".07", ".00"), "x:09000000" if edit[0] != "b" else "09")
    if done != "0" or tell("d 1") != "00000000":
        wrong.append(f"a write from the old page went into another chunk: {done} {message!r}")
    # the page of the chunk that is there now writes it
    now = age_of(second)
    done, _, message = write(now, "x:05000000" if now and now[0] != "b" else "05") if now else ("0", [], "no id")
    if done != "1" or tell("d 1")[:2] != "05":
        wrong.append(f"the chunk that is there now cannot be written: {done} {message!r}")
# a program its user has stopped (SIGSTOP) is stopped still after a write, done or refused: it is stopped
# for the write, and only what heappopotamus stopped does it start again
def state(pid):
    return open(f"/proc/{pid}/stat").read().rsplit(")", 1)[1].split()[0]


look()
pid = int(re.search(r"\(pid (\d+)", ask("index-delta", "0"))[1])
os.kill(pid, signal.SIGSTOP)
for _ in range(100):
    if state(pid) == "T":
        break
    time.sleep(0.01)
now = age_of(second)
done, _, message = write(now, "x:06000000" if now and now[0] != "b" else "06") if now else ("0", [], "no id")
after = state(pid)
refused, _, _ = write("b1.00", "00")
if done != "1" or after != "T" or state(pid) != "T":
    wrong.append(f"a program stopped by its user: the write {done} {message!r}, its state after {after}, after a refused one {state(pid)}")
os.kill(pid, signal.SIGCONT)
if tell("d 1")[:2] != "06":
    wrong.append(f"a program stopped by its user: started again, its byte is {tell('d 1')[:2]}, not the 06 written")

# the toy ends when it has no more to read, with no malloc or free since the last look: told all the same
look()
to.close()
ended = ""
for _ in range(30):
    time.sleep(0.1)
    ended += ask("refresh", NL + T.join(["0", "0", "30000", "30000", "9", "", "150"]))
    if "ended" in ended or "gone" in ended:
        break
root = next((l for l in ask("index-delta", "0").split(NL) if l.startswith("n" + T + "." + T)), "")
if "the program has ended" not in ended or "ended" not in root:
    wrong.append(f"the program ended and it was not told: said {ended[-120:]!r}, the map's name {root[-60:]!r}")
p.stdin.close()
p.wait(20)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
