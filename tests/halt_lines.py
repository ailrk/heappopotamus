#!/usr/bin/env python3
"""halt_lines.py HEAPPOPOTAMUS PROGRAM SOURCE LIBRARY LIBRARY_SOURCE [WRAPPER | attached]: a program (started by WRAPPER in its place: env; or attached to) that is halted at lines of its code, over the protocol as lopan
speaks it: `do halt` and `do unhalt`, what is offered, the signs (toys/halt_lines.cc). Prints what isn't so"""
import os, re, subprocess, sys, tempfile, time

hp, program, source, library, library_source, *wrapper = sys.argv[1:]
T, NL = "\t", "\n"
at = {}
for file in (source, library_source):
    for n, line in enumerate(open(file), 1):
        word = re.search(r"at: (\w+)", line)
        if word:
            at[word[1]] = n
state = tempfile.mkdtemp()
go = os.path.join(state, "go")
wrong = []
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=dict(os.environ, XDG_STATE_HOME=state))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip(NL)
    return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")


def expect(what, so, seen=""):
    if not so:
        wrong.append(f"{what}: {str(seen)[:300]}")


def plain(field):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m[1], m[1]), field)


root, version, said = {}, "", []


def look(flags="can-halt"):
    """a look as a window has it: the root's attributes after it, and how it is halted (why, or empty)"""
    global version
    answer = ask("refresh", flags + NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
    first, *rest = answer.split(NL)
    said.extend(plain(l) for l in rest if l.startswith("say"))
    first = first.split(T)
    if first[0] == "1":
        index = ask("index-delta", version).split(NL)
        version = index[0].split(" ")[-1]
        if index[0].startswith("full") or any(l.split(T)[:2] == ["node", "."] for l in index[1:]):
            if not index[0].startswith("full"):
                marked = [l for l in index[1:] if l.split(T)[:2] == ["node", "."]][0]
                root["how"] = marked
            for k in [k for k in root if k != "how"]:
                del root[k]
            root.update((f[2], plain(T.join(f[3:]))) for f in (l.split(T) for l in index[1:]) if f[:2] == ["a", "."] and len(f) > 3)
    return plain(first[4]) if len(first) > 4 and first[3] == "halted" else ""


def marks(sign):
    return sorted(tuple(plain(f) for f in v.split(T)[1:]) for k, v in root.items() if k.startswith("mark:") and v.split(T)[0] == sign)


def do(word, first, last=None, name="", file=source):
    done, message = ask("do", word + NL + T.join(["file", file, str(first), str(last or first), *([name] if name else [])])).split(T)
    return int(done), plain(message)


def halts(secs=3):
    """why it stands, within so many seconds"""
    end = time.time() + secs
    while time.time() < end:
        why = look()
        if why:
            return why
        time.sleep(0.05)
    return ""


def on():
    """Space twice"""
    look("can-halt paused halt")
    look()


def tried(what, line, last=None, name="", file=source, at_line=None, secs=3):
    """a halt at a line, met there and nowhere else, three times; and taken away"""
    done, message = do("halt", at[line], at[last] if last else None, name, file)
    expect(f"{what}: `do halt`", done, message)
    for _ in range(3):
        why = halts(secs)
        there = marks("here")
        expect(f"{what}: it halts", why, message)
        expect(f"{what}: and the sign is there", len(there) == 1 and there[0][2] == file and there[0][3] == str(at[at_line or line]), (why, there))
        expect(f"{what}: the halt's own sign, too", len(marks("halt")) == 1, marks("halt"))
        on()
        if not why:
            break
    # (it may stand there again already)
    taken = do("unhalt", at[line], at[last] if last else None, name, file)
    expect(f"{what}: taken away", taken[0], taken)
    on()
    look()
    expect(f"{what}: no sign is left", not marks("halt") and not marks("here"), (marks("halt"), marks("here")))
    return message


ask("hello", "3")
own = subprocess.Popen([program, library, go]) if wrapper == ["attached"] else None
if own:
    time.sleep(0.3)
    ask("open", T.join([str(own.pid), "site"]))
else:
    ask("open", T.join([*wrapper, "site", program, library, go] if wrapper else [program, "site", library, go]))
for _ in range(100):
    look()
    if any(k.startswith("offer:") for k in root):
        break
    time.sleep(0.1)
expect("it is offered", root.get("offer:halt") == T.join(["file", "Halt when this line allocates", "!halt"]) and
       root.get("offer:unhalt") == T.join(["file", "Don't halt here any more", "halt"]), {k: v for k, v in root.items() if "offer" in k})
expect("no sign at first", not marks("halt") and not marks("here"))
time.sleep(0.3)

# what allocates, and how it is said
said_of = tried("through a wrapper", "by_wrapper")
expect("through a wrapper: which function", "by_wrapper" in said_of, said_of)
tried("in the wrapper", "wrapper")
tried("a maker", "maker")
tried("a whole function", "maker_head", "maker_end", "order_new", at_line="maker")
tried("the line that an inlined function has", "inlined")
for library_line in ("vector", "map", "hash", "shared"):
    tried(f"through the C++ library: {library_line}", library_line)

# what doesn't halt, and why
done, message = do("halt", at["by_maker"])
expect("a line that only calls what allocates", done and not halts(0.6), message)
do("unhalt", at["by_maker"])
done, message = do("halt", at["never"])
expect("a line that hasn't allocated yet", done and "never" in message and not halts(0.6), message)
do("unhalt", at["never"])
expect("a line without code", do("halt", at["comment"]) == (0, "no code from this line is in this program"), do("halt", at["comment"]))
expect("another file", do("halt", 3, file="/no/such/file.c") == (0, "no code from this file is in this program"), do("halt", 3, file="/no/such/file.c"))
expect("a word that isn't offered", ask("do", "dance" + NL + T.join(["file", source, "1", "1"])).startswith("0"))
expect("no address", ask("do", "halt").startswith("0"))
expect("nothing to take away", do("unhalt", at["one"])[0] == 0)

# the code has moved: by the function's name, and that is said
done, message = do("halt", 2, 3, "order_new")
expect("moved", done and "the code has changed" in message, message)
why = halts()
expect("moved: it halts there", "order_new" in why, why)
expect("moved: the sign is at the function", marks("halt") and marks("halt")[0][3] == str(at["maker_head"]), marks("halt"))
do("unhalt", at["maker_head"], at["maker_end"], "order_new")
on()

# in the tab of the whole program, each with its line, and taken back there
do("halt", at["never"])
do("halt", at["never"])
look()
expect("the same line twice is one halt", len(marks("halt")) == 1, marks("halt"))
t = ask("files", T.join([".", "1", "halt when"])).split(T)
row = next((l for l in plain(t[2]).split(NL) if "never" in l), "")
expect("a row of the tab", f"line {at['never']}" in row and "yes" in row, t[2][:300])
edit = next((plain(f) for l in plain(t[3]).split(NL) for f in l.split(T) if "halt:" in f and "@" in f), "")
answer = ask("edit", T.join(["write", edit.replace("\\", "\\\\"), "", "no"])).split(T)
look()
expect("taken back in the tab", answer[0] == "1" and not marks("halt"), (edit, answer, marks("halt")))
undo = plain(answer[1]).split(T) if len(answer) > 1 else []
if len(undo) == 4:
    ask("edit", T.join(undo))
look()
expect("and that undone", len(marks("halt")) == 1, (undo, marks("halt")))
# (on a slow machine the program itself may have changed since the look before: then once more)
for _ in range(10):
    do("unhalt", at["never"])
    look()
    if root.get("how", "").endswith("shown"):
        break
    do("halt", at["never"])
    look()
expect("a sign that comes or goes is no change of the program", root.get("how", "").endswith("shown"), root.get("how"))
do("unhalt", at["never"])

# sixteen, and no more
full = [do("halt", at["never"], at["never"] + k)[0] for k in range(17)]
expect("sixteen at once", full == [1] * 16 + [0], full)
done, message = do("unhalt", at["never"])
expect("all of a line at once", done and "16" in message, message)

# a library that is loaded later
expect("a library that isn't there yet", do("halt", at["later"], file=library_source)[0] == 0)
do("halt", at["later"], at["later"], "", library_source)
do("halt", at["never"])
open(go, "w").close()
for _ in range(40):
    look()
    time.sleep(0.05)
    if do("halt", at["later"], file=library_source)[0]:
        break
expect("then it halts there", "later" in halts(), said[-2:])
do("unhalt", at["later"], file=library_source)
do("unhalt", at["never"])
on()

ran = [halts(0.5)]
expect("it runs on when all are taken away", ran == [""], ran)

# and nothing is offered of a program that has ended
do("halt", at["never"])
if own:
    own.kill()
    own.wait()
else:
    os.kill(int(re.search(r"pid (\d+)", " ".join(said))[1]) if re.search(r"pid (\d+)", " ".join(said)) else 0, 15)
for _ in range(20):
    look()
    time.sleep(0.05)
expect("ended: no offer and no sign", not any(k.startswith(("offer:", "mark:")) for k in root), root)
expect("ended: it can't be halted", do("halt", at["one"])[0] == 0)
p.stdin.close()
p.wait(20)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
