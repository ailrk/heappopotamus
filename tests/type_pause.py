#!/usr/bin/env python3
"""type_pause.py HEAPPOPOTAMUS PROGRAM WALKS PAGES: paused by type, where a look has only a runtime's pages, another grain needs
the objects: the pause is of a new moment then, all of it, and says so. PROGRAM: tests/type_pause.c, whose heap changes at each
SIGUSR1. WALKS, PAGES: the plugins of tests/type_look.py. Prints what is wrong; exits 1 if anything is."""
import os, re, shutil, signal, subprocess, sys, tempfile, time

hp, program = sys.argv[1:3]
T, NL = "\t", "\n"
ALL = T.join(["0", "0", "30000", "30000", "20", "", "150"])  # near enough to read each chunk
wrong = []


def expect(what, ok, got=""):
    if not ok:
        wrong.append(f"{what}: {str(got)[:500]!r}")


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m[1], m[1]), s)


def escape(s):
    return s.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")


class Session:
    def __init__(self, plugin):
        self.state = tempfile.mkdtemp()
        own = os.path.join(self.state, "heappopotamus")
        os.makedirs(own + "/allocators")
        os.makedirs(own + "/runtimes")
        open(own + "/allocators/fake.spec", "w").write("allocator fakert\ndetect table_put\ndescribe fake\n")
        shutil.copy(plugin, own + "/runtimes/fake.so")
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  env=dict(os.environ, XDG_STATE_HOME=self.state, XDG_CONFIG_HOME=self.state))
        self.ask("open", program + T + "type")
        time.sleep(1)
        self.look("all")
        self.pid = int(re.search(r"pid (\d+)", self.index())[1])

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        return self.p.stdout.read(int(self.p.stdout.readline().decode().split(T)[1])).decode(errors="replace")

    def look(self, flags="", view=ALL):
        return self.ask("refresh", flags + NL + view)

    def index(self, have="0"):
        return self.ask("index-delta", have)

    def step(self):
        """the program's next: ten objects fewer, filled with the next number, three chunks of malloc's more"""
        os.kill(self.pid, signal.SIGUSR1)
        time.sleep(0.3)

    def woken(self):
        """how often it has gone to wait: it only does so for step(), and each time it was stopped, by ptrace too, it does once more"""
        time.sleep(0.05)
        return int(re.search(r"^voluntary_ctxt_switches:\t(\d+)", open(f"/proc/{self.pid}/status").read(), re.M)[1])

    def page(self, i, tab=""):
        f = self.ask("files", T.join([i, "1"] + ([tab] if tab else []))).rstrip(NL).split(T)
        spans = [[unescape(x) for x in l.split(T)] for l in unescape(f[3]).split(NL) if l] if len(f) > 3 else []
        return unescape(f[2]).split(NL) if len(f) > 2 else [], spans

    def write(self, edit, text):
        f = [unescape(x) for x in self.ask("edit", T.join(["write", escape(edit), "", escape(text)])).split(T)]
        return f[0], f[1].split(T) if len(f) > 1 else [], f[2] if len(f) > 2 else ""

    def end(self):
        self.p.stdin.write(b"quit\t0\n")
        self.p.stdin.close()
        self.p.wait(10)
        shutil.rmtree(self.state)


def objects(index):
    m = re.search(r"^n\talloc-fakert\t.*, (\d+) chunks", index, re.M)
    return int(m[1]) if m else -1


def filled(index):
    """what the made-up heap's chunks are filled with, as their texts on the map say"""
    of = [l.split(T)[2] for l in index.split(NL) if l.startswith("t\talloc-fakert/")]  # (after it: what it was before)
    return sorted({b for l in of for b in re.findall(r"\b(11|22|33|44)(?: ?\1){3}", l)}), "read in the pause" in " ".join(of)


def told(said):
    """the line of the pause's new moment: in the log, and in the stats"""
    return (len(re.findall(r"^say\t\.\t\*\*paused\*\*, about as the program was when you changed to", said, re.M)),
            re.findall(r"^stat\theap\tpaused\t([^\t]*)", said, re.M))


def marks(index):
    return [l for l in index.split(NL) if re.search("\t(new|removed)(\t|$)", l)]


# the made-up one without pages: the pause's own look, as always, and nothing said
walks = Session(sys.argv[3])
walks.look("paused")
walks.step()
walks.ask("grain", "address")
said = walks.look("paused")
expect("objects kept: the pause's own moment", objects(walks.index()) == 64 and told(said) == (0, []), (objects(walks.index()), said))
walks.end()

s = Session(sys.argv[4])
# something of C's changed in the pause, by type: written, shown, and put back after the new moment
s.ask("grain", "address")
s.look()
heap = [l.split(T)[1] for l in s.index().split(NL) if re.match(r"n\t0x[0-9a-f]+\theap/", l)]
c = next((i for i in heap if "01 01 01 01" in NL.join(s.page(i, "bytes")[0])), "none")
if c == "none":
    expect("a chunk of the program's own by address", False, [(i, s.page(i, "bytes")[0][:3]) for i in heap[:3]])
s.ask("grain", "type")
s.look()
said = s.look("paused")
expect("paused: nothing said of another moment", told(said) == (0, []), said)
found = s.ask("find", "5" + T + "0x10000000")
expect("an address looked for in the pause is looked up now, and that is said", NL + "0x10000000" + T in found and "(as the program is now)" in found, found)
lines, spans = s.page(c, "bytes")
cells = [x for x in spans if len(x) > 7 and x[7].startswith("b")]
undo = []
if not cells:
    expect("a chunk's bytes can be written by type", False, (c, lines[:3]))
else:
    before = s.woken()
    done, undo, message = s.write(cells[0][7], "5a")
    expect("written in the pause", done == "1", message)
    expect("a write stops it for a moment (or a stop isn't seen here at all)", s.woken() > before)

# another grain: 54 objects of the next step, bytes and all, though the index is asked for before a refresh
s.step()
s.ask("grain", "address")
now = s.index()
expect("no answer from the look before", objects(now) == 54, objects(now))
s.step()
said = s.look("paused")
now = s.index()
expect("the new moment: objects", objects(now) == 54, objects(now))
expect("the new moment: their bytes are of it, too", filled(now) == (["22"], False), filled(now))
expect("the new moment is said, once, and in the stats", told(said) == (1, ["at by address"]), told(said))
said = s.look("paused")
expect("and stays said in the stats alone", told(said) == (0, ["at by address"]), told(said))
found = s.ask("find", "5" + T + "0x10000000")
expect("an object that is there is found, in the map as it is", NL + "0x10000000" + T in found and "as the program is now" not in found, found)
expect("one that is gone isn't", NL + "0x10001f80" + T not in s.ask("find", "5" + T + "0x10001f80"))
expect("nor on the map", "0x10000000\t" in now and "0x10001f80\t" not in now)

# what was written is there, and its undo works
if undo:
    lines, spans = s.page(c, "bytes")
    x = next(x for x in spans if x[:3] == cells[0][:3] and len(x) > 7)
    expect("what was written is there", lines[int(x[0]) - 1][int(x[1]) - 1:][:2] == "5a", lines[int(x[0]) - 1])
    done, _, message = s.write(undo[1], undo[3])
    lines, _ = s.page(c, "bytes")
    expect("and is put back", done == "1" and lines[int(x[0]) - 1][int(x[1]) - 1:][:2] == "01", (done, message, lines[int(x[0]) - 1]))

# by type again, and back: the same moment, not a third
s.ask("grain", "type")
said = s.look("paused")
expect("by type again: the same moment, still said", told(said) == (0, ["at by address"]) and "own/Main" in s.index(), told(said))
s.step()
s.ask("grain", "address")
said = s.look("paused")
now = s.index()
expect("and by address again, too", (objects(now), filled(now), told(said)) == (54, (["22"], False), (0, ["at by address"])),
       (objects(now), filled(now), told(said)))

# it goes on: the program as it is, nothing said any more
said = s.look()
now = s.index()
expect("it goes on", (objects(now), filled(now)[0], told(said)) == (34, ["44"], (0, [])), (objects(now), filled(now), told(said)))
s.end()

# nothing came since the new moment: what did between the two is no change after the pause
s = Session(sys.argv[4])
s.look("paused")
s.step()
before = s.woken()
s.ask("grain", "address")
s.look("paused")
expect("it isn't stopped for the new moment", objects(s.index()) == 54 and s.woken() == before, (before, s.woken()))
have = s.index().split(NL)[0].split(" ")[1]
s.look()
delta = s.index(have)
expect("after the pause: no change that is only of the two moments", not marks(delta), marks(delta)[:3])
s.look("paused")
s.ask("grain", "type")
said = s.look("paused")
expect("the next pause is its own moment again", told(said) == (0, []), said)

# it has ended meanwhile: its objects can't be read, and that is said
s.look()
s.look("paused")
os.kill(s.pid, signal.SIGKILL)
time.sleep(0.5)
s.ask("grain", "address")
said = s.look("paused")
expect("ended in the pause: said", "the program has ended since" in said, said)
s.end()
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
