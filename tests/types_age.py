#!/usr/bin/env python3
"""types_age.py HEAPPOPOTAMUS AGED: by type a big heap is read now and then, and the map says how old what it shows is, when it is
old (aged.c: the Ticks tell the true age). One that ends is read once more as it stands still, and then all is as it left it; one
that is killed can't be, and the map says that it is from before. Prints what is wrong; exits 1 if anything is."""
import os, re, signal, subprocess, sys, tempfile, time

hp, aged = sys.argv[1:3]
wrong = []
clock = lambda: time.clock_gettime(time.CLOCK_MONOTONIC)
unescape = lambda t: re.sub(r"\\(.)", lambda m: {"t": "\t", "n": "\n"}.get(m[1], m[1]), t)


def number(path):
    return float(open(path).read())


class Watched:
    def __init__(self, at, seconds, grain="type", stones=200000):
        env = dict(os.environ, XDG_STATE_HOME=at, XDG_CACHE_HOME=at, XDG_CONFIG_HOME=at)
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env)
        self.pid = int(re.search(r"\(pid (\d+)", self.ask("open", "\t".join([aged, grain, str(stones), str(seconds), at])))[1])
        self.told, self.nodes = "", {}

    def ask(self, word, body=""):
        self.p.stdin.write(f"{word}\t{len(body.encode())}\n{body}".encode())
        self.p.stdin.flush()
        return self.p.stdout.read(int(self.p.stdout.readline().split(b"\t")[1])).decode(errors="replace")

    def look(self, flags=""):
        """the program's name on the map, and how many there are of each type"""
        self.told += self.ask("refresh", flags + "\n0\t0\t300000\t300000\t9\t\t150")
        self.nodes = {f[1]: f[7] for f in (l.split("\t") for l in self.ask("index-delta", "0").split("\n")) if f[0] == "n" and len(f) > 7}
        many = (re.match(r"(Tick|Beat|Stone)\s+x([\d,]+)", n) for n in self.nodes.values())
        return next((n for n in self.nodes.values() if "(pid " in n), ""), {m[1]: int(m[2].replace(",", "")) for m in many if m}

    def threads(self):
        """what they do: t, held by ptrace"""
        return {open(f"/proc/{self.pid}/task/{t}/stat").read().rsplit(") ", 1)[1][0] for t in os.listdir(f"/proc/{self.pid}/task")}

    def end(self):
        self.p.stdin.close()
        self.p.wait(20)
        if os.path.exists(f"/proc/{self.pid}"):
            wrong.append("the map is closed, and the program is still there")


def ages(stones):
    """a program with so many Stones, looked at to its end. False: it was read so fast that nothing was ever old"""
    with tempfile.TemporaryDirectory() as at:
        return aged_to_its_end(at, stones)


def aged_to_its_end(at, stones):
    old = new = 0
    paused = set()
    w = Watched(at, 22, stones=stones)
    end = clock() + 90
    while clock() < end:
        before = clock()
        root, many = w.look()
        after = clock()
        if ", ended)" in root:
            break
        if "Tick" in many:
            said = re.search(r"as it was (\d+) s ago", root)
            read = number(at + "/began") + many["Tick"] / 100  # when what is shown was so
            # (told in whole seconds, from 5 on; and the list of chunks may be a look older than the reading)
            if said and not max(4, before - read - 2.5) < int(said[1]) < after - read + 0.5:
                wrong.append(f"{after - read:.1f} s old, and said: {root}")
            if not said and before - read > 7:
                wrong.append(f"{after - read:.1f} s old, and nothing said: {root}")
            old, new = old + bool(said), new + (not said)
            if said and not paused:  # in a pause no time goes by
                for _ in range(3):
                    paused.add(w.look("paused")[0])
                    time.sleep(1.1)
        time.sleep(0.4)
    # (that nothing was new is no fault: where a reading takes 5 s, what it says is old when it is there)
    if not old and new and not wrong and stones < 1600000:
        w.end()
        return False
    if not old or len(paused) != 1:
        wrong.append(f"not all was seen: old {old}, new {new}, in the pause {paused}")
    # its end: until it is read the map says from when it is, and not that all of it was never freed
    while "being read" in root and clock() < end:
        if "before it ended. Its end is being read" not in root or "never freed" in w.told:
            wrong.append(f"its end is not read yet: {root} {'never freed' in w.told}")
        time.sleep(0.2)
        root, many = w.look()
    beats = number(at + "/beats")
    if "as it was" in root or "never freed" not in w.told or many.get("Tick") != 100 or many.get("Stone") != stones or many.get("Beat") != beats:
        wrong.append(f"its end: {root} {many}, Beats made: {beats}, told: {'never freed' in w.told}")
    # a value is written while it stands so, and nothing of it runs on
    page = w.ask("files", "\t".join([next(i for i, n in w.nodes.items() if n.startswith("Tick ")), "1", "values"])).rstrip("\n").split("\t")
    spans = [[unescape(f) for f in l.split("\t")] for l in unescape(page[3]).split("\n")]
    place = next(s for s in spans if len(s) > 7 and s[7] and s[5].startswith("at = "))
    if not w.ask("edit", "\t".join(["write", place[7], "", "1.5"])).startswith("1"):
        wrong.append("a value can't be written after its end")
    time.sleep(0.3)
    if w.threads() != {"t"} or number(at + "/beats") != beats:
        wrong.append(f"it runs on after its end: {w.threads()}, {beats} Beats, then {number(at + '/beats')}")
    w.end()
    return True


# (it is read again after ten times what a reading took: one of half a second is never 5 s old)
stones = 200000
while not ages(stones):
    stones *= 2

with tempfile.TemporaryDirectory() as at:
    w = Watched(at, 1000)
    end = clock() + 60
    while "Tick" not in w.look()[1] and clock() < end:
        time.sleep(0.3)
    time.sleep(2.5)
    w.look()
    os.kill(w.pid, signal.SIGKILL)
    for _ in range(3):
        time.sleep(0.4)
        root, many = w.look()
    if not re.search(r", gone\).*, as it was (\d+ s|just) before it ended$", root) or "Tick" not in many or "never freed" in w.told:
        wrong.append(f"killed: {root} {many}, told: {'never freed' in w.told}")
    w.end()
# one that ends in the middle of a reading: that is let go, and nothing of it is mixed with what is there at the end
with tempfile.TemporaryDirectory() as at:
    w = Watched(at, 1000)
    root = ""
    while "being read" not in root and not any(n.startswith("Tick ") for n in w.nodes.values()) and clock() < end + 60:
        root, many = w.look()
    if "being read" not in root:
        wrong.append(f"its first reading was through at one look: {root}")
    os.kill(w.pid, signal.SIGUSR1)
    while ("being read" in root or ", ended)" not in root) and clock() < end + 60:
        time.sleep(0.2)
        root, many = w.look()
    beats = number(at + "/beats")
    if many != {"Tick": 100, "Stone": 200000, "Beat": beats}:
        wrong.append(f"ended while it was read: {root} {many}, Beats made: {beats}")
    w.end()
# one that ends in a pause: another map in the pause says nothing of threads that nobody has tried to stop yet; the end is told after
with tempfile.TemporaryDirectory() as at:
    w = Watched(at, 1000)
    while "Tick" not in w.look()[1] and clock() < end + 60:
        time.sleep(0.2)
    w.look("paused")
    os.kill(w.pid, signal.SIGUSR1)
    time.sleep(1)
    w.ask("grain", "site")
    w.look("paused")
    early, w.told = w.told, ""
    for _ in range(3):
        w.look()
    if "has ended" in early or w.told.count("has ended and waits, its memory as it left it") != 1 or "could not be stopped" in w.told or w.threads() != {"t"}:
        wrong.append(f"ended in a pause: in it {early[-300:]!r}, then {w.told[-600:]!r}, {w.threads()}")
    w.end()
# by call site: what nothing points to is asked at the first look, not at each after it, and again at the end
with tempfile.TemporaryDirectory() as at:
    w = Watched(at, 1000, "site")
    root, many = w.look()
    os.kill(w.pid, signal.SIGUSR1)
    while ", ended)" not in root and clock() < end + 60:
        time.sleep(0.1)
        root, many = w.look()
    lost = next((n for n in w.nodes.values() if n.startswith("forget ")), "")
    if not re.search(r"50 chunks .*(none pointed to|\d+ not pointed to \([^)]*\))$", lost):
        wrong.append(f"what nothing points to at its end: {lost or root}")
    w.end()
for line in wrong[:10]:
    print(line)
sys.exit(1 if wrong else 0)
