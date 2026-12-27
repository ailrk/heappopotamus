#!/usr/bin/env python3
"""pick.py HEAPPOPOTAMUS PICK PLAIN: "read these bytes as Account" (toys/pick.c, PLAIN the same without debug info): a
type picked for a chunk by its name, its beginning or its number, for all of a call site's, and taken back; what is
picked is told as the reader's choice; a value written through it is what the program gets. Prints what is wrong;
exits 1 if anything is."""
import os, re, subprocess, sys, tempfile, time

hp, toy, plain = sys.argv[1:4]
T, NL = "\t", "\n"
wrong = []
d = tempfile.mkdtemp()
out = os.path.join(d, "out")


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)


def escape(s):
    return s.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")


def expect(what, true, shown=""):
    if not true:
        wrong.append(f"{what}: {shown!r}")


class Program:
    def __init__(self, path):
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  env=dict(os.environ, XDG_STATE_HOME=d))
        self.ask("open", T.join([path, "address", out]))
        self.chunks, until = [], time.time() + 20
        while len(self.chunks) < 4 and time.time() < until:
            time.sleep(0.4)
            self.ask("refresh", NL + T.join(["0", "0", "30000", "30000", "20", "", "150"]))
            nodes = [l.split(T) for l in self.ask("index-delta", "0").split(NL) if l.startswith("n" + T)]
            self.chunks = [f[1] for f in nodes if f[3] == "chunk" and f[7].split()[0] == "take"]

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        head = self.p.stdout.readline().decode().rstrip(NL)
        return self.p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

    def panel(self, chunk, key="+0"):
        f = self.ask("files", T.join([chunk, "1", "bytes", "panel", key])).rstrip(NL).split(T)
        return unescape(f[2]), [[unescape(x) for x in l.split(T)] for l in unescape(f[3]).split(NL) if l]

    def edit_on(self, chunk, row):
        """the id of the cell on the panel's row that begins so"""
        text, spans = self.panel(chunk)
        for n, line in enumerate(text.split(NL), 1):
            if re.match(r"  " + row, line):
                return next((x[7] for x in spans if int(x[0]) == n and len(x) > 7 and x[7]), "")
        return ""

    def write(self, edit, text):
        f = [unescape(x) for x in self.ask("edit", T.join(["write", escape(edit), "", escape(text)])).split(T)]
        return f[0] == "1", f[1], f[2]

    def end(self):
        self.p.stdin.close()
        self.p.wait(10)


t = Program(toy)
expect("four chunks", len(t.chunks) == 4, t.chunks)
if len(t.chunks) == 4:
    one, three, more, small = t.chunks
    THIS, ALL = "this chunk", "all of this call site"
    before = t.panel(one)[0]
    expect("not known at first", "read so as you chose" not in before and re.search(r"this chunk +as found", before), before)
    expect("those that fit, the best first", re.search(r"^ +1  \S*.*Account +fits$", before, re.M), before)

    for typed in ["Account", "account", "acco", "1"]:
        done, undo, message = t.write(t.edit_on(one, THIS), typed)
        text = t.panel(one)[0]
        expect(f"{typed!r} picks it", done and "read so as you chose" in text and re.search(r"^  number .* 4711$", text, re.M) and re.search(r"^  balance .* 12\.5$", text, re.M), [message, text])
        expect(f"{typed!r}: no other chunk is read so", "you chose" not in t.panel(more)[0])
        back = undo.split(T)
        done, _, _ = t.write(unescape(back[1]), unescape(back[3]))
        expect(f"{typed!r}: undone", done and t.panel(one)[0] == before, t.panel(one)[0])

    done, _, message = t.write(t.edit_on(one, THIS), "acc")
    expect("a beginning two have", not done and "Account" in message and "Access" in message, message)
    done, _, message = t.write(t.edit_on(one, THIS), "Twin")
    expect("a name two have: their numbers are said", not done and re.search(r"2 types are called so: .* [0-9]+, [0-9]+$", message), message)
    for typed in ["Nothing", "999", "0"]:
        done, _, message = t.write(t.edit_on(one, THIS), typed)
        expect(f"{typed!r} is refused, and why", not done and message, message)
    done, _, message = t.write(t.edit_on(small, THIS), "Account")
    expect("one that is too big", not done and "8 bytes" in message, message)

    gone = re.sub(r"^(as:c:)[0-9a-f]+", r"\g<1>10", t.edit_on(one, THIS))
    done, _, message = t.write(gone, "Account")
    expect("a chunk that is not there", not done and "not there" in message, message)

    done, _, message = t.write(t.edit_on(one, ALL), "Account")
    texts = [t.panel(c)[0] for c in t.chunks]
    expect("all of a call site", done and all("read so as you chose" in x for x in texts[:3]) and "you chose" not in texts[3], [message, *texts])
    third = t.panel(three, "+30")[0]
    expect("three in a row", "3 of 3 in this chunk" in third and re.search(r"^  number .* 502$", third, re.M), third)
    page = unescape(t.ask("files", T.join([one, "1", "bytes"])).split(T)[2])
    expect("the page says whose word it is", "Account, as you chose" in page, page[:200])

    done, undo, message = t.write(t.edit_on(one, "balance"), "600")
    time.sleep(0.2)
    has = open(out).readline().split()[0]
    expect("what is written through it is what the program gets", done and has == "600", [message, has])

    done, _, message = t.write(t.edit_on(one, ALL), "-")
    expect("taken back", done and "you chose" not in t.panel(more)[0], message)
t.end()

t = Program(plain)
if t.chunks:
    text = t.panel(t.chunks[0])[0]
    expect("without debug info nothing is offered, and that is said", "no debug info with a type that fits" in text and "this chunk" not in text, text)
t.end()
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
