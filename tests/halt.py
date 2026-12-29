#!/usr/bin/env python3
"""halt.py HEAPPOPOTAMUS MOVING DIR [ROUNDS]: a pause that halts the program (`halt` beside `paused` in a refresh), over the
protocol, of a program that moves all the time (toys/moving.c): it stands still for as long, the map is of that moment, a value can be
written and undone in it, it goes on when told, at `quit`, at `open` and when heappopotamus is killed; who doesn't ask for it gets
what there was before. Prints what is wrong; exits 1 if anything is."""
import mmap, os, re, signal, struct, subprocess, sys, time

hp, moving, folder = sys.argv[1:4]
rounds = int(sys.argv[4]) if len(sys.argv) > 4 else 5
T, NL = "\t", "\n"
wrong = []

def expect(what, ok, seen=""):
    if not ok:
        wrong.append(f"{what} ({seen})" if seen != "" else what)

def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)

def escape(s):
    return s.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")

class Source:
    made = 0

    def __init__(self, *args, what=moving):
        self.view = ["0", "0", "30000", "30000", "0.05", "", "150"]
        Source.made += 1 # (each its own: one that runs beside would move the other's)
        self.file = os.path.join(folder, f"counts{Source.made}")
        with open(self.file, "wb") as f:
            f.write(bytes(4096))
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.said = self.ask("open", T.join([what, "address", self.file, *args]))
        self.f = open(self.file, "rb")
        self.m = mmap.mmap(self.f.fileno(), 4096, prot=mmap.PROT_READ)
        until = time.time() + 60
        while not self.count(2) and time.time() < until:
            time.sleep(0.01)
        self.pid = self.count(8)
        for _ in range(3):
            self.look()
            time.sleep(0.2)

    def count(self, i):
        return struct.unpack_from("<Q", self.m, i * 8)[0]

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        head = self.p.stdout.readline().decode().rstrip(NL)
        return self.p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

    def look(self, flags=""):
        """the answer's first line, in fields"""
        first, _, self.news = self.ask("refresh", flags + NL + T.join(self.view)).partition(NL)
        return first.split(T)

    def map(self):
        """all of it, but for the first line, which counts the answers"""
        return [l for l in self.ask("index-delta", "0").split(NL) if not l.startswith("full ")]

    def into(self, box):
        """the view on this box, near enough for what is in it to have boxes"""
        for _ in range(6):
            at = next((l.split(T) for l in self.map() if l.startswith("b" + T + box + T)), None)
            if not at:
                return
            x, y, w, h = map(float, at[2:6])
            self.view = [str(x), str(y), str(x + w), str(y + h), "20", "", "150"]
            self.look()
            time.sleep(0.1)

    def page(self, id):
        text, spans = [unescape(x) for x in self.ask("files", id + T + "1").rstrip(NL).split(T)[2:4]]
        return text, [[unescape(x) for x in l.split(T)] for l in spans.split(NL) if l]

    def write(self, edit, text):
        """done, the undo's fields, what is said"""
        back = [unescape(x) for x in self.ask("edit", T.join(["write", escape(edit), "", escape(text)])).split(T)]
        return back[0], back[1].split(T), back[2]

    def moves(self, s=0.05):
        was = [self.count(i) for i in range(3)]
        time.sleep(s)
        return [self.count(i) - was[i] for i in range(3)]

    def goes_on(self):
        return any(all(self.moves(0.1)) for _ in range(20))

    def end(self):
        self.p.stdin.close()
        self.p.wait()

def left_stopped(pid):
    """a thread of it is stopped, or somebody's"""
    for _ in range(200):
        states = []
        try:
            for tid in os.listdir(f"/proc/{pid}/task"):
                with open(f"/proc/{pid}/task/{tid}/stat") as f:
                    states.append(f.read().rsplit(")", 1)[1].split()[0])
        except OSError:
            continue
        if not any(x in "tT" for x in states):
            return False
        time.sleep(0.01)
    return True

s = Source()
expect("open says that it can", "can-halt" in s.said.split(T)[2].split(" "), s.said)
expect("it moves", s.goes_on())

# as before for who doesn't ask
for flags in ("paused", "paused other-word"):
    got = s.look(flags)
    expect(f"`{flags}`: three fields, as before", len(got) == 3, got)
    expect(f"`{flags}`: the program runs on", s.goes_on())
got = s.look("paused halt")
expect("a pause that began without it doesn't halt, and says so", len(got) == 4 and got[3] and got[3] != "halted" and s.goes_on(), got)
s.look()

s.into("heap")
longest = 0
for turn in range(rounds):
    since = time.time()
    got = s.look("paused halt")
    longest = max(longest, time.time() - since)
    expect("halted", len(got) == 4 and got[3] == "halted" and got[0] == "1", got)
    expect("nothing moves", not any(s.moves(0.3 if turn else 2)), "it does")
    first = s.map()
    expect("the next look says it as well", s.look("paused halt")[3:] == ["halted"])
    expect("and the map stays", s.map() == first)
    # a chunk of it, its page, and a value in it written and put back: it stays held for that
    chunks = [l.split(T)[1] for l in first if l.startswith("n" + T) and l.split(T)[3] == "chunk"]
    expect("chunks are on the map", chunks)
    if chunks:
        text, spans = s.page(chunks[-1])
        expect("a page in it is of the pause's moment", text and "not at the pause" not in text, text[:80])
        cells = [x for x in spans if len(x) > 7 and x[7].startswith("n")]
        expect("its number can be written", cells, text[:200])
        if cells:
            done, undo, says = s.write(cells[0][7], "4242")
            expect("a value is written", done == "1" and s.page(chunks[-1])[0] != text, says)
            done, _, says = s.write(undo[1], undo[3])
            expect("and put back", done == "1" and s.page(chunks[-1])[0] == text, says)
        expect("it is held after that", s.look("paused halt")[3:] == ["halted"] and not any(s.moves()))
    got = s.look("")
    expect("told to go on it does", len(got) == 3 and s.goes_on(), got)
expect("none is left stopped", not left_stopped(s.pid))

# `paused` alone after it: it goes on, and the pause stays
s.look("paused halt")
got = s.look("paused")
expect("`halt` taken away: it goes on", len(got) == 3 and s.goes_on(), got)
s.look()

# told to go on while a long answer is made: it does at once, and not after it
big = Source("big")
big.look("paused halt")
big.ask("grain", "type")
def send(word, body):
    big.p.stdin.write(f"{word}\t{len(body)}\n{body}".encode())
    big.p.stdin.flush()
def answer():
    size = int(big.p.stdout.readline().decode().rstrip(NL).split(T)[1])
    return big.p.stdout.read(size).decode(errors="replace").split(NL)[0].split(T)
was = big.count(0)
since = time.time()
send("refresh", "paused halt" + NL + T.join(big.view))
time.sleep(0.3)
expect("it stands while the answer is made", big.count(0) == was)
told = time.time()
send("refresh", "")
while big.count(0) == was and time.time() < since + 20:
    time.sleep(0.001)
went = time.time() - told
first, then = answer(), answer()
took = time.time() - since
print(f"a long answer: {took * 1000:.0f} ms with the next, and the program went on after {went * 1000:.0f}", file=sys.stderr)
expect("told to go on in the middle of an answer, it does", went < 0.2 and took > 0.6, (round(went, 3), round(took, 3)))
expect("both are answered", len(first) == 4 and len(then) == 3 and big.goes_on(), (first, then))
expect("and it can be halted again", big.look("paused halt")[3:] == ["halted"] and not any(big.moves()))
big.end()

# another grain keeps it, `quit` lets go (and ends what was opened)
s.look("paused halt")
s.ask("grain", "site")
expect("another grain keeps it", s.look("paused halt")[3:] == ["halted"] and not any(s.moves()))
since = time.time()
s.end()
expect("at the end nothing waits", time.time() - since < 2, round(time.time() - since, 1))
expect("and the program is gone", not os.path.exists(f"/proc/{s.pid}"))

# killed while it is held, whoever opened it: what was opened ends with it
s = Source()
s.look("paused halt")
s.p.kill()
s.p.wait()
time.sleep(0.2)
expect("heappopotamus killed: what it opened has ended", not os.path.exists(f"/proc/{s.pid}") or open(f"/proc/{s.pid}/stat").read().rsplit(")", 1)[1].split()[0] == "Z")

# killed by its user while it is held: it ends at once, and that is said
s = Source()
s.look("paused halt")
os.kill(s.pid, signal.SIGKILL)
time.sleep(0.3)
s.look("paused halt")
s.look()
time.sleep(0.2)
expect("the program killed while it is held: said", "ended" in s.ask("refresh", NL) or "gone" in s.ask("index-delta", "0") or not os.path.exists(f"/proc/{s.pid}"))
s.end()

# a second process in the same memory runs on: that is said, and it ends with the map
s = Source("shares")
got = s.look("paused halt")
was = s.count(3)
time.sleep(0.1)
expect("shares: halted, and the other one named", got[3:] == ["halted"] and f"moving (pid {s.count(9)}) has the same memory" in s.news, (got, s.news))
expect("shares: which runs on", s.count(3) > was and not any(s.moves()))
s.look()
s.end()
expect("shares: it is gone with the map", not os.path.exists(f"/proc/{s.count(9)}"))

# another program in its place, before and while
s = Source("exec")
for _ in range(rounds * 4):
    got = s.look("paused halt")
    expect("exec: halted", got[3:] == ["halted"], got)
    expect("exec: nothing moves", not any(s.moves(0.02)))
    s.look()
    time.sleep(0.05)
expect("exec: it goes on", s.goes_on())
s.end()
print("; ".join(dict.fromkeys(wrong)), end="")
print(f"longest until it stood and was read: {longest * 1000:.0f} ms", file=sys.stderr)
sys.exit(1 if wrong else 0)
