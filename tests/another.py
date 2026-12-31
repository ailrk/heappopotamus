#!/usr/bin/env python3
"""another.py HEAPPOPOTAMUS ANOTHER STATIC setuid|- [SHELL...]: a program that starts another in its place (exec; toys/another.c) is
followed into that one: what the last one has from malloc is on the map, 300 blocks by last_ones, and nothing of those
before it. By each way to start one; behind a script of each SHELL, `env -i` and several in a row; with threads that are in the
middle of an allocation; if the start fails, it goes on being seen. What it runs besides (fork, vfork, posix_spawn) is not
in it. Into a program that can't take the tap (STATIC, ANOTHER linked statically, if it is there) nothing of ours is handed, and that is said.
Prints what is wrong; exits 1 if anything is."""
import os, re, shutil, subprocess, sys, tempfile, time

hp, toy, static = sys.argv[1:4]
shells = sys.argv[5:]
T, NL = "\t", "\n"
wrong = []
d = tempfile.mkdtemp()
said_by_it = os.path.join(d, "said")


def script(name, text):
    path = os.path.join(d, name)
    open(path, "w").write(text)
    os.chmod(path, 0o755)
    return path


class Map:
    def __init__(self, *argv, grain="site"):
        if os.path.exists(said_by_it):
            os.remove(said_by_it)
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  env=dict(os.environ, XDG_STATE_HOME=d))
        self.ask("hello", "3")
        self.ask("open", T.join([argv[0], grain, *argv[1:]]))

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        head = self.p.stdout.readline().decode().rstrip(NL)
        if not head:
            raise EOFError(word)
        return self.p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

    def look(self):
        """the news, and how many blocks by which of the toy's functions the map has"""
        news = self.ask("refresh", NL + T.join(["0", "0", "30000", "30000", "9", "", "150"]))
        index = self.ask("index-delta", "0")
        by = {}
        for name in ("first_ones", "last_ones", "after_it", "childs_ones"):
            m = re.search(rf"^n\t[^\t]*\t\.\t[^\n]*\b{name}\b[^\n]*?(\d+) chunks?", index, re.M)
            if m:
                by[name] = int(m.group(1))
        return news, by, index

    def until(self, want, seconds=8):
        news, by, end = "", {}, time.time() + seconds
        while time.time() < end:
            n, by, self.index = self.look()
            news += n
            if by == want:
                break
            time.sleep(0.1)
        return news, by

    def close(self):
        self.p.stdin.close()
        self.p.wait(20)


LAST = [toy, "last", said_by_it]
ways = {
    "execv": [toy, "v", *LAST],
    "execve": [toy, "ve", *LAST],
    "execvp": [toy, "vp", *LAST],
    "three in a row": [toy, "v", toy, "ve", toy, "vp", *LAST],
    "with threads that allocate": [toy, "threads", *LAST],
    "a cleared environment": [toy, "clean", *LAST],
    "after children by vfork, fork and posix_spawn": [toy, "children", *LAST],
    "a small stack and many variables": [toy, "small", *LAST],
    "env -i": ["/usr/bin/env" if os.path.exists("/usr/bin/env") else "env", "-i", *LAST],
}
for shell in shells:
    ways["a script of " + os.path.basename(shell)] = [
        script("by-" + os.path.basename(shell), f"#!{shell}\nx=1\nexec {' '.join(LAST)}\n")]
for name, argv in ways.items():
    for _ in range(30 if "threads" in name else 1):
        m = Map(*argv)
        news, by = m.until({"last_ones": 300})
        if by != {"last_ones": 300}:
            wrong.append(f"{name}: {by}")
        if "malloc is not seen" in news:
            wrong.append(f"{name}: it is said not to be seen")
        if re.search(r"\bremoved\b", m.index):
            wrong.append(f"{name}: what the one before had is shown as removed")
        given = open(said_by_it).read() if os.path.exists(said_by_it) else "nothing"
        want = "own=1 preload=/nowhere/theirs.so ring=-" if "cleared" in name else "own=- preload=- ring=-"
        if given != want:
            wrong.append(f"{name}: the last one was given {given}")
        m.close()

m = Map(toy, "fails")
news, by = m.until({"first_ones": 500, "after_it": 200})
if by != {"first_ones": 500, "after_it": 200} or "in its place" in news:
    wrong.append(f"a start that fails: {by} {news[:100]!r}")
m.close()

raised = os.path.join(d, "raised")  # (setuid, though to nobody else)
shutil.copy(toy, raised)
if sys.argv[4] == "setuid":
    os.chmod(raised, 0o4755)

# asked for a page at any moment of it, by type and by address too: it answers, and never with what the first one had
for grain in ("site", "type", "address"):
    m = Map(toy, "v", toy, "threads", toy, "v", *LAST, grain=grain)
    ids = []
    for n in range(40):
        news, by, index = m.look()
        ids += [l.split(T)[1] for l in index.split(NL) if l.startswith("n" + T)][-5:]
        for one in ids[-20:]:
            m.ask("files", one + T + "1")
    if "first_ones" in index or (grain == "site" and by != {"last_ones": 300}):
        wrong.append(f"asked all the time, by {grain}: {by}")
    m.close()

# not followed, and that is said; the program runs as it would, and was given nothing of ours
for name, argv in {"one linked statically": [toy, "v", static, "last", said_by_it],
                   "a setuid one": [toy, "v", raised, "last", said_by_it],
                   "arguments nearly too long": [toy, "much", *LAST],
                   "the ring closed before": [toy, "closed", *LAST]}.items():
    if static in argv and not os.path.exists(static) or raised in argv and sys.argv[4] != "setuid":
        continue
    m = Map(*argv)
    news, by = m.until(None, 2)
    if by or "malloc is not seen" not in news:
        wrong.append(f"{name}: {by}, {'not ' if 'malloc is not seen' not in news else ''}said")
    given = open(said_by_it).read() if os.path.exists(said_by_it) else "nothing"
    if given != "own=- preload=- ring=-":
        wrong.append(f"{name}: it was given {given}")
    m.close()

# one linked statically has no tap that takes our variables out: what it runs isn't taken for it, nor held at its end
if os.path.exists(static):
    os.environ["SAID"] = said_by_it
    m = Map(static, "runs", toy, "child")
    news, by = m.until(None, 2)
    if by or not os.path.exists(said_by_it):
        wrong.append(f"what a static one runs: {by}, {'' if os.path.exists(said_by_it) else 'never '}came back")
    m.close()

print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
