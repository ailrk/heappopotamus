#!/usr/bin/env python3
"""halts.py HEAPPOPOTAMUS CACHE [attached]: a program is halted at what happens in its memory, as it is set on the map (the tab `halt when`):
at the 1,001st entry of a cache that is to have 1,000, as one more is allocated, as a block is freed, as one is freed twice. It stands
then, the map is of that moment, it says why, where and by which calls, and it goes on when the window does. CACHE: toys/cache.c, built with
-g. `attached`: to programs that run already (needs the rights). Prints what is wrong; exits 1 if anything is."""
import atexit, ctypes, os, re, subprocess, sys, time

hp, cache = sys.argv[1:3]
attached = "attached" in sys.argv[3:]
T, NL = "\t", "\n"
wrong = []
atexit.register(lambda: print("; ".join(dict.fromkeys(wrong)), end="", flush=True)) # (also if it ends early)

def expect(what, ok, seen=""):
    if not ok:
        wrong.append(f"{what} ({seen})" if seen != "" else what)

unescape = lambda s: re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)
escape = lambda s: s.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")

class Source:
    def __init__(self, grain, *args, first="can-halt"):
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.view = ["0", "0", "30000", "30000", "1", "", ""]
        self.its = subprocess.Popen([cache, *args], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) if attached else None
        time.sleep(0.5 if attached else 0)
        said = self.ask("open", T.join([str(self.its.pid), grain] if attached else [cache, grain, *args]))
        self.pid = self.its.pid if attached else int(re.search(r"\(pid (\d+)\)", said)[1])
        self.look(first)
        time.sleep(0.5)

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        head = self.p.stdout.readline().decode().rstrip(NL)
        return self.p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

    def look(self, flags=""):
        self.told = self.ask("refresh", flags + NL + T.join(self.view)).split(NL)
        return [unescape(x) for x in self.told[0].split(T)]

    def names(self):
        return {unescape(f[1]): unescape(f[7]) for f in (l.split(T) for l in self.ask("index-delta", "0").split(NL)) if f[0] == "n"}

    def parents(self):
        return {unescape(f[1]): unescape(f[2]) for f in (l.split(T) for l in self.ask("index-delta", "0").split(NL)) if f[0] == "n"}

    def tab(self, id):
        f = self.ask("files", T.join([escape(id), "1", "halt when"])).rstrip(NL).split(T)
        cells = [[unescape(x) for x in l.split(T)] for l in unescape(f[3]).split(NL) if l]
        return unescape(f[2]), [c[7] for c in cells if len(c) > 7 and c[7]]

    def set(self, id, row, value):
        text, cells = self.tab(id)
        expect(f"`{id}` has the row {row}", len(cells) > row, text)
        if len(cells) <= row:
            return "0", "", ""
        back = [unescape(x) for x in self.ask("edit", T.join(["write", escape(cells[row]), "", value])).split(T)]
        return back[0], back[1], back[2]

    def until_halt(self, s=20):
        end = time.time() + s
        while time.time() < end:
            got = self.look()
            if len(got) > 3:
                return got
            time.sleep(0.1)
        return []

    def threads(self):
        """the state of each of its threads"""
        out = ""
        if not os.path.exists(f"/proc/{self.pid}"):
            return "gone"
        for tid in os.listdir(f"/proc/{self.pid}/task"):
            with open(f"/proc/{self.pid}/task/{tid}/stat") as f:
                out += f.read().rsplit(")", 1)[1].split()[0]
        return out

    def end(self, aborts=False):
        self.p.stdin.close()
        self.p.wait()
        if attached:
            time.sleep(0.3)
            if aborts: # (the C library ends it, as it would without us)
                expect("a second free ends it as ever", self.its.wait(20) == -6, self.its.returncode)
                return
            expect("what was attached to lives on", self.its.poll() is None and not set(self.threads()) & set("tT"), (self.its.poll(), self.threads()))
            self.its.kill()
            self.its.wait()

def stands(s, got, why, place):
    expect("halted", len(got) == 6 and got[3] == "halted", got)
    expect("it says why", len(got) == 6 and re.fullmatch(why, got[4]) and len(got[4]) <= 100, got)
    expect("and where", len(got) == 6 and got[5] == place, (got, place))
    expect("every thread is held", set(s.threads()) == {"t"}, s.threads())
    expect("a window that missed it hears it again", s.look("paused halt")[3:] == got[3:], s.told[0])
    expect("and still stands", set(s.threads()) == {"t"}, s.threads())

def goes_on(s):
    got = s.look()
    expect("without `paused` it goes on", len(got) == 3 and not set(s.threads()) & set("tT"), (got, s.threads()))

# more than 1,000 of a type
s = Source("type")
for _ in range(30):
    s.look()
    entry, name = next(((i, n) for i, n in s.names().items() if i.startswith("type/Entry")), ("", ""))
    # (known by type as soon as pointers were followed; and who makes them, as soon as one was read that lives)
    if re.search(r"x1,0\d\d ", name) and "now 1," in s.tab(entry)[0]:
        break
    time.sleep(0.2)
expect("the cache's type is on the map", entry, s.names())
text, cells = s.tab(entry)
expect("what can be asked of a type", "one more is allocated" in text and re.search(r"more than so many live +no +now 1,0\d\d", text) and len(cells) == 2, text)
live = int(re.search(r"now ([\d,]+)", text)[1].replace(",", ""))
expect("no number is refused", s.set(entry, 1, "many")[0] == "0")
done, undo, _ = s.set(entry, 1, str(live + 2))
expect("a limit is set, and can be taken back", done == "1" and undo.endswith(T + "no") and f"more than so many live  {live + 2:,}" in s.tab(entry)[0], (done, undo, s.tab(entry)[0]))
got = s.until_halt()
# (attached to, a call may give up waiting on a very busy machine: then it is the next one, which may be a harmless one)
more = lambda n: r"[\d,]+" if attached else f"{live + n:,}"
stands(s, got, rf"{more(3)} live: Entry, more than {live + 2:,}", entry)
name = s.names().get(entry, "")
# (by type a few more or fewer: the new one is known once a pointer leads to it, and an old pointer on a stack may lead to a block
# that is another's by now)
shown = int(re.search(r"x([\d,]+) ", name + "x0 ")[1].replace(",", ""))
expect("the map is of that moment", live - 30 <= shown <= live + 30, (live, got, name))
text = s.tab(entry)[0]
expect("the calls that led there", re.search(r"cache\.c:\d+, in entry_new", text) and "in replace" in text and "the program stands still" in text, text)
expect("each of them once", not re.search(r"^( *cache\.c:\d+, in \w+)\n\1$", text, re.M), text)
guilty = "request_timed_out" in text
goes_on(s)
stands(s, s.until_halt(), rf"{more(4)} live: Entry, more than {live + 2:,}", entry) # (at the next new high, not each time it is over the limit)
expect("the guilty one among them", (guilty or attached) and (guilty or "request_timed_out" in s.tab(entry)[0]), text)
goes_on(s)
expect("nor asked any more", s.set(entry, 1, "no")[0] == "1" and " no " in s.tab(entry)[0])

# one more is allocated: each time
expect("one more", s.set(entry, 0, "yes")[0] == "1")
for _ in range(2):
    stands(s, s.until_halt(), r"one more is allocated: Entry, 88 B", entry)
    expect("it goes on, to the next", len(s.look()) == 3, s.told[0])
# told to go on before the question before that is answered: it does, and the next halt is a halt like any other
for k in range(20):
    got = s.until_halt()
    expect("halted again and again", got[3:4] == ["halted"] and set(s.threads()) == {"t"}, (k, got, s.threads()))
    s.look("paused halt")
    body = NL + T.join(s.view)
    s.p.stdin.write("".join(f"refresh\t{len(flags + body)}\n{flags}{body}" for flags in ("paused halt", "")).encode())
    s.p.stdin.flush()
    for _ in range(2):
        s.p.stdout.read(int(s.p.stdout.readline().decode().rstrip(NL).split(T)[1]))
# nobody asks any more: it goes on by itself, and only the next question hears of the next halt
expect("halted once more", s.until_halt())
s.set(entry, 0, "no")
time.sleep(29)
expect("it stands for as long as somebody may ask", set(s.threads()) == {"t"}, s.threads())
time.sleep(3)
expect("nobody asked for 30 s: it goes on by itself", not set(s.threads()) & set("tT"), s.threads())
expect("and that is what the next look says", len(s.look("paused halt")) == 4 and "halted" not in s.look(), s.told[0])
s.end()
# closed as it stands, before anybody heard of it; and another opened on the same connection
if attached:
    s = Source("site")
    s.set("site-entry_new", 0, "yes")
    time.sleep(0.5)
    s.end()
    # nobody asks from before the halt on: it goes on by itself, and is never said to stand
    s = Source("site")
    s.set("site-entry_new", 0, "yes")
    time.sleep(1)
    expect("it stands, though nobody asked yet", set(s.threads()) == {"t"}, s.threads())
    time.sleep(32)
    expect("and goes on by itself", not set(s.threads()) & set("tT"), s.threads())
    expect("it isn't said to stand", len(s.look()) == 3 and not any("stands still" in l for l in s.told), s.told)
    stands(s, s.until_halt(), r"one more is allocated: entry_new, 88 B", "site-entry_new")
    s.end()
else:
    s = Source("site")
    s.set("site-entry_new", 0, "yes")
    time.sleep(0.5)
    pid = s.pid
    s.pid = int(re.search(r"\(pid (\d+)\)", s.ask("open", T.join([cache, "site"])))[1])
    s.look("can-halt")
    time.sleep(0.5)
    expect("the one before is gone", not os.path.exists(f"/proc/{pid}") or pid == s.pid)
    s.set("site-entry_new", 0, "yes")
    stands(s, s.until_halt(), r"one more is allocated: entry_new, 88 B", "site-entry_new")
    s.end()

# by call site, and a window that knows nothing of halts: it is told in words, and goes on after a pause
s = Source("site", first="")
expect("a call site has the tab, too", s.set("site-entry_new", 0, "yes")[0] == "1")
expect("such a window is told", s.until_halt() and any(l.startswith("say") and "stands still" in l and "Space, wait a second, and press it again" in l for l in s.told), s.told)
expect("it stands although that window asks on", len(s.look()) > 3 and set(s.threads()) == {"t"}, s.threads())
expect("taken away while it stands", s.set("site-entry_new", 0, "no")[0] == "1")
s.look("paused")
expect("in the pause", set(s.threads()) == {"t"}, s.threads())
goes_on(s)
# a block of it is freed
s.look()
names = s.names()
s.view[5] = next(i for i in names if i.startswith("site-entry_new/"))
s.view[4] = "20"
for _ in range(5):
    s.look()
def a_chunk():
    """one that will be freed: not one that is held (Entry's `users`). Those stay for ever, and the program makes more of them all the time"""
    with open(f"/proc/{s.pid}/mem", "rb") as mem:
        for i, up in s.parents().items():
            if i.startswith("0x") and up.startswith("site-entry_new"):
                mem.seek(int(i, 16) + 4)
                if mem.read(4) == bytes(4):
                    return i
    return ""
# (each lives for some milliseconds, on a slow machine for some hundred. The map is of the last look: a while after it the one on it is
# gone as it is asked for, and its address another's. If it is there still, the program is halted at it, rightly: then a longer while)
gone = False
for n in range(10):
    chunk = a_chunk()
    time.sleep(min(0.05 * 2**n, 3))
    if chunk and s.tab(chunk)[1] and s.set(chunk, 0, "yes")[0] == "1":
        end = time.time() + 2
        while time.time() < end and not gone and len(s.look()) == 3:
            gone = any(f"{chunk} was freed before the program could be halted" in l for l in s.told)
    if gone:
        expect("and isn't waited for any more", not re.search(r"it is freed +yes", s.tab(chunk)[0]), s.tab(chunk)[0])
        break
    if chunk:
        s.set(chunk, 0, "no")
    s.look("paused halt") # (halted, it stands until the window has paused)
    s.look()
expect("a block that is gone is said to be, and its address's next one isn't taken for it", gone, s.told)
# in a pause it is there still. (Its thread may be in free already, and be through before it is judged: then another one)
for _ in range(5):
    for _ in range(3):
        s.look("paused halt")
    chunk = a_chunk()
    expect("a block of its is on the map", chunk)
    if not chunk:
        break
    expect("as it is freed", s.set(chunk, 0, "yes")[0] == "1", s.tab(chunk)[0])
    got, end = [], time.time() + 20
    while time.time() < end and len(got) <= 3 and not any(f"{chunk} was freed before" in l for l in s.told):
        got = s.look()
        time.sleep(0.01)
    if len(got) > 3 or time.time() >= end:
        break
if chunk:
    expect("a block that is waited for is met", len(got) > 3, s.told)
    stands(s, got, rf"the block at {chunk} is about to be freed", chunk)
    expect("it is still there", chunk in s.names())
    expect("who frees it", "in entry_free" in s.tab(chunk)[0], s.tab(chunk)[0])
    goes_on(s)
    time.sleep(0.3)
    expect("it is halted once by that", len(s.look()) == 3)
s.end()

# a call site that has a block only now and then, asked for as it has none
s = Source("site", "letters")
time.sleep(1) # (by then every other call was seen)
for _ in range(3):
    for _ in range(200):
        s.look()
        if "site-letter_new" not in s.names():
            break
        time.sleep(0.01)
    expect("asked of a site that has no block just now", s.set("site-letter_new", 0, "yes")[0] == "1")
    got = s.until_halt()
    expect("halted as it has one", len(got) == 6 and got[4] == "one more is allocated: letter_new, 300 B", got)
    s.set("site-letter_new", 0, "no")
    s.look()
s.end()

# another program runs in its place: a box's condition was the first one's, `freed twice` is asked of whichever it is
if not attached:
    s = Source("site", "again")
    expect("a limit far away", s.set("site-entry_new", 1, "1000000")[0] == "1" and s.set(".", 0, "yes")[0] == "1")
    end = time.time() + 15
    while time.time() < end and not any("isn't waited for any more" in l for l in s.told):
        s.look()
        time.sleep(0.05)
    expect("that is said", any("another program runs in its place" in l and "isn't waited for" in l for l in s.told), s.told)
    time.sleep(0.5)
    s.look()
    expect("and so in the tab", re.search(r"so many live +no", s.tab("site-entry_new")[0]), s.tab("site-entry_new")[0])
    expect("but what is the program's own", re.search(r"yes", s.tab(".")[0]), s.tab(".")[0])
    expect("and the new one can be halted", s.set("site-entry_new", 0, "yes")[0] == "1" and s.until_halt())
    s.end()

# in a pause that held nothing: from the halt on it is of that moment
s = Source("site")
s.look()
s.look("paused")
live = int(re.search(r"now ([\d,]+)", s.tab("site-entry_new")[0])[1].replace(",", ""))
s.set("site-entry_new", 1, str(live + 6))
end = time.time() + 20
while time.time() < end and len(got := s.look("paused")) < 4:
    time.sleep(0.1)
stands(s, got, rf"{live + 7:,} live: entry_new, more than {live + 6:,}", "site-entry_new")
expect("the pause's map is of the halt now", f"{live + 7} chunks" in s.names().get("site-entry_new", ""), (live, s.names().get("site-entry_new")))
goes_on(s)
s.end()

# one of its threads can't be stopped (it waits for its child): those that allocate stand all the same, and are heard of after it
if not attached:
    s = Source("site", "child")
    s.set("site-entry_new", 0, "yes")
    for k in range(2):
        got = s.until_halt()
        expect("halted, too", len(got) == 6 and got[4] == "one more is allocated: entry_new, 88 B", (k, got))
        there = lambda: re.search(r"[\d,]+ chunks", s.names().get("site-entry_new", "") + "0 chunks")[0]
        was = there()
        time.sleep(5)
        expect("and stands", s.look("paused halt")[3:] == got[3:] and there() == was, (k, s.told[0], was, there()))
        s.look()
    s.end()
else: # (nothing of ours is in it that they could stand in: if somebody else has one of its threads, as gdb would, there is no halt)
    ptrace = ctypes.CDLL(None, use_errno=True).ptrace
    ptrace.argtypes = [ctypes.c_long, ctypes.c_long, ctypes.c_void_p, ctypes.c_void_p]
    s = Source("site")
    tid = max(map(int, os.listdir(f"/proc/{s.pid}/task")))
    expect("we have a thread of it", ptrace(0x4206, tid, None, None) == 0, os.strerror(ctypes.get_errno())) # PTRACE_SEIZE
    s.set("site-entry_new", 0, "yes")
    end = time.time() + 20
    while time.time() < end and not any("couldn't be halted there" in l for l in s.told):
        time.sleep(0.1)
        expect("not halted", len(s.look()) == 3, s.told[0])
    expect("and why", any(re.search(r"couldn't be halted there: .*holds it", l) for l in s.told), s.told)
    expect("nor asked any more", re.search(r"allocated +no", s.tab("site-entry_new")[0]), s.tab("site-entry_new")[0])
    expect("it goes on", not set(s.threads()) & set("tT"), s.threads())
    os.kill(s.pid, 9)
    os.waitpid(tid, 0x40000000) # __WALL: as long as its tracer hasn't heard that the thread ended, the program isn't over
    s.its.wait()
    s.p.stdin.close()
    s.p.wait()

# freed twice
s = Source("site", "twice")
expect("the program's own row", s.set(".", 0, "yes")[0] == "1", s.tab(".")[0])
stands(s, s.until_halt(90), r"0x[0-9a-f]+ is freed a second time", ".")
text = s.tab(".")[0]
expect("who does, and who did before", text.count("in request_timed_out") == 2 and "it was freed before in" in text, text)
s.end(aborts=True)
sys.exit(1 if wrong else 0)
