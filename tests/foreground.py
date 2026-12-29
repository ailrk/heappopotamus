#!/usr/bin/env python3
"""foreground.py HEAPPOPOTAMUS PROGRAM SHELL...: a program in the foreground of a terminal is attached to, as somebody has it: a
shell with job control has started it, in a terminal of its own. After attaching, after a value was written and put back, and
after heappopotamus has ended (told to, or killed in the very moment it holds the program still), the program is still the
terminal's foreground and runs, its shell has said nothing of a stop, and Ctrl-C ends it. A program stopped by SIGSTOP and
sent on, as a shell does hear of it, is what this must see: tried first, or nothing said here would mean anything.
Prints what was wrong; exits 1 if anything was."""
import os, pty, re, select, signal, subprocess, sys, time

hp, program, shells = sys.argv[1], sys.argv[2], sys.argv[3:]
T, NL = "\t", "\n"
wrong = []


class Source:
    def __init__(self):
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)

    def send(self, word, body=""):
        self.p.stdin.write(f"{word}\t{len(body.encode())}\n".encode() + body.encode())
        self.p.stdin.flush()

    def ask(self, word, body=""):
        self.send(word, body)
        head = self.p.stdout.readline().decode().rstrip(NL).split(T)
        return head[0], self.p.stdout.read(int(head[1])).decode(errors="replace") if len(head) > 1 else ""

    def end(self):
        self.send("quit")
        self.p.wait(20)


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)


def escape(s):
    return s.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")


def byte_of(s):
    """the first byte of the big buffer: (the id to write it by, what it is)"""
    s.ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
    _, index = s.ask("index-delta", "0")
    for _ in range(8):
        big = [l.split(T)[1] for l in index.split(NL) if l.startswith("a" + T + "mmapped") and l.split(T)[2] == "pages"]
        if big:
            f = s.ask("files", big[0] + T + "1")[1].rstrip(NL).split(T)
            lines = unescape(f[2]).split(NL)
            for x in ([unescape(v) for v in l.split(T)] for l in unescape(f[3]).split(NL) if l):
                if len(x) > 7 and x[7].startswith("b"):
                    return x[7], lines[int(x[0]) - 1][int(x[1]) - 1 : int(x[1]) - 1 + int(x[2])]
        boxes = {l.split(T)[1]: l.split(T) for l in index.split(NL) if l.startswith("b" + T)}
        if "mmapped" in boxes:
            x, y, w, h = map(float, boxes["mmapped"][2:6])
            s.ask("refresh", NL + T.join([str(x), str(y), str(x + w), str(y + h), "20", "", "150"]))
        time.sleep(0.3)
        _, index = s.ask("index-delta", "0")
    return None


def write(s, at, text):
    """(done, the write that undoes it, why not)"""
    _, t = s.ask("edit", T.join(["write", escape(at), "", escape(text)]))
    f = [unescape(x) for x in t.split(T)]
    return f[0] == "1", f[1].split(T) if len(f) > 1 else [], f[2] if len(f) > 2 else t


def state(pid):
    try:
        return open(f"/proc/{pid}/stat").read().rsplit(")", 1)[1].split()[0]
    except OSError:
        return "gone"


class Terminal:
    """a shell in a terminal of its own, and the program it was told to start"""
    def __init__(self, shell):
        self.name = os.path.basename(shell)
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.environ.update(PS1="$ ", TERM="dumb", HOME="/nonexistent")
            os.execv(shell, [shell, "-i"] if self.name not in ("bash", "zsh") else [shell, {"bash": "--norc", "zsh": "-f"}[self.name], "-i"])
        self.heard = ""
        self.hear(0.7)
        os.write(self.fd, f"{program} > /dev/null\n".encode())
        for _ in range(60):
            self.hear(0.05)
            self.runs = os.tcgetpgrp(self.fd)
            if self.runs != self.pid and state(self.runs) != "gone":
                break
        time.sleep(0.5)

    def hear(self, seconds):
        until = time.time() + seconds
        while time.time() < until:
            if select.select([self.fd], [], [], 0.02)[0]:
                try:
                    self.heard += os.read(self.fd, 65536).decode(errors="replace")
                except OSError:
                    break

    def not_so(self):
        """what is wrong with the program's place in front of its terminal; empty: nothing"""
        self.hear(0.3)
        for _ in range(50):  # (one that was held goes on by itself, at once)
            if state(self.runs) not in ("T", "t"):
                break
            time.sleep(0.02)
        said = re.search(r"[^\n]*([Ss]topped|[Ss]uspended)[^\n]*", self.heard)
        return ", ".join(["the program is " + ("gone" if state(self.runs) == "gone" else "stopped")] * (state(self.runs) in ("gone", "T", "t"))
                         + ["it is in the background"] * (os.tcgetpgrp(self.fd) != self.runs)
                         + [f"its shell said {said.group(0).strip()!r}" if said else ""] * bool(said))

    def is_so(self, when):
        no = self.not_so()
        if no:
            wrong.append(f"{self.name}: {when}: {no}")
        return not no

    def ctrl_c(self, when):
        os.write(self.fd, b"\x03")
        self.hear(0.4)
        if state(self.runs) not in ("gone", "Z"):
            wrong.append(f"{self.name}: {when}: Ctrl-C does not end the program")

    def close(self):
        for pid in (self.runs, self.pid):
            try:
                if pid > 1:  # (0: the terminal had no foreground; that would be this test's own group)
                    os.kill(pid, signal.SIGKILL)
            except OSError:
                pass
        os.waitpid(self.pid, 0)
        os.close(self.fd)


held = 0
for shell in shells:
    # what must be seen
    t = Terminal(shell)
    os.kill(t.runs, signal.SIGSTOP)
    time.sleep(0.005)
    os.kill(t.runs, signal.SIGCONT)
    if not t.not_so():
        wrong.append(f"{t.name}: a stop its shell hears of was not seen: this test sees nothing")
    t.close()

    # attached to, written in, put back, let go of
    t, s = Terminal(shell), Source()
    word, said = s.ask("open", f"{t.runs}{T}address")
    if word != "ok":
        wrong.append(f"{t.name}: could not attach: {said}")
        s.p.kill()
        t.close()
        continue
    time.sleep(0.5)
    t.is_so("attached to")
    byte = byte_of(s)
    if not byte:
        wrong.append(f"{t.name}: no byte to write")
    else:
        at, was = byte
        done, undo, why = write(s, at, "5a" if was != "5a" else "41")
        t.is_so("a value written")
        back = write(s, undo[1], undo[3]) if done and len(undo) == 4 else (False, [], "")
        if not done or not back[0]:
            wrong.append(f"{t.name}: not written ({why}), or not put back ({back[2]})")
        t.is_so("and put back")
    s.end()
    t.is_so("heappopotamus ended")
    t.ctrl_c("after it all")
    t.close()

    # killed while it holds the program still: seen stopped by its tracer (t), and ended that moment
    for turn in range(6):
        t, s = Terminal(shell), Source()
        s.ask("open", f"{t.runs}{T}address")
        time.sleep(0.4)
        byte = byte_of(s)
        until, caught = time.time() + 5, False
        if byte:
            at, was = byte
            for k in range(400):  # (all but the first are stale and hold it as long: what is there is read while it stands)
                s.send("edit", T.join(["write", escape(at), "", "5a"]))
        while byte and time.time() < until and not caught:
            caught = state(t.runs) == "t"
        s.p.send_signal(signal.SIGKILL)
        s.p.wait()
        held += caught
        t.is_so("heappopotamus killed" + " while it held the program" * caught)
        t.ctrl_c("heappopotamus killed")
        t.close()

if shells and not held and not wrong:
    wrong.append("heappopotamus was never caught holding the program")
print("\n".join(wrong), end="\n" * bool(wrong))
print(f"(caught holding {held} of {6 * len(shells)})", file=sys.stderr)
sys.exit(1 if wrong else 0)
