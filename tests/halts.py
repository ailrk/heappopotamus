#!/usr/bin/env python3
"""halts.py HEAPPOPOTAMUS CACHE: a program is halted at what happens in its memory, as it is set on the map (the tab `halt when`):
at the 1,001st entry of a cache that is to have 1,000, as one more is allocated, as a block is freed, as one is freed twice. It stands
then, the map is of that moment, it says why, where and by which calls, and it goes on when the window does. CACHE: toys/cache.c, built with
-g. Prints what is wrong; exits 1 if anything is."""
import os, re, subprocess, sys, time

hp, cache = sys.argv[1:3]
T, NL = "\t", "\n"
wrong = []

def expect(what, ok, seen=""):
    if not ok:
        wrong.append(f"{what} ({seen})" if seen != "" else what)

unescape = lambda s: re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)
escape = lambda s: s.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")

class Source:
    def __init__(self, grain, *args, first="can-halt"):
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.view = ["0", "0", "30000", "30000", "1", "", ""]
        said = self.ask("open", T.join([cache, grain, *args]))
        self.pid = int(re.search(r"\(pid (\d+)\)", said)[1])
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

    def end(self):
        self.p.stdin.close()
        self.p.wait()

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
stands(s, got, rf"{live + 3:,} live: Entry, more than {live + 2:,}", entry)
name = s.names().get(entry, "")
# (by type a few more or fewer: the new one is known once a pointer leads to it, and an old pointer on a stack may lead to a block
# that is another's by now)
shown = int(re.search(r"x([\d,]+) ", name + "x0 ")[1].replace(",", ""))
expect("the map is of that moment", live - 30 <= shown <= live + 30, (live, got, name))
text = s.tab(entry)[0]
expect("the calls that led there, the guilty one among them", re.search(r"cache\.c:\d+, in entry_new", text) and "in replace" in text and "request_timed_out" in text and "the program stands still" in text, text)
goes_on(s)
stands(s, s.until_halt(), rf"{live + 4:,} live: Entry, more than {live + 2:,}", entry) # (at the next new high, not each time it is over the limit)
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
expect("such a window is told", s.until_halt() and any(l.startswith("say") and "stands still" in l and "Space twice" in l for l in s.told), s.told)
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
chunk = next((i for i, up in s.parents().items() if i.startswith("0x") and up.startswith("site-entry_new")), "")
expect("a block of its is on the map", chunk)
if chunk:
    expect("as it is freed", s.set(chunk, 0, "yes")[0] == "1", s.tab(chunk)[0])
    stands(s, s.until_halt(), rf"the block at {chunk} is about to be freed", chunk)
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

# freed twice
s = Source("site", "twice")
expect("the program's own row", s.set(".", 0, "yes")[0] == "1", s.tab(".")[0])
stands(s, s.until_halt(90), r"0x[0-9a-f]+ is freed a second time", ".")
text = s.tab(".")[0]
expect("who does, and who did before", text.count("in request_timed_out") == 2 and "it was freed before in" in text, text)
s.end()
print("; ".join(dict.fromkeys(wrong)), end="")
sys.exit(1 if wrong else 0)
