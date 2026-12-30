#!/usr/bin/env python3
"""gdb.py HEAPPOPOTAMUS CACHE ORDERS STEPS NOTES [CASE...]: from the map into gdb (`heappopotamus gdb PID`), as the tab `halt when` gives the command: from a halt it
stands in the very call, from a block and out of a pause wherever the program is, the block is $block with its type, and when gdb ends, however
that happens, the program goes on. CACHE: toys/cache.c, ORDERS: tests/gdb.cc, STEPS: tests/gdb_steps.c, NOTES: tests/gdb.rs (-: there is none),
built with -g.
The case attached_to is only run when named: a program attached to lets nobody in (HEAPPOPOTAMUS needs the rights to attach). Prints what is wrong; exits 1 if anything is."""
import atexit, os, re, shutil, signal, subprocess, sys, tempfile, time

hp, cache, orders, steps, notes = sys.argv[1:6]
only = sys.argv[6:]
T, NL = "\t", "\n"
wrong = []
atexit.register(lambda: print("; ".join(dict.fromkeys(wrong)), end="", flush=True)) # (also if it ends early)

def expect(what, ok, seen=""):
    if not ok:
        wrong.append(f"{what} ({seen})" if seen != "" else what)

unescape = lambda s: re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)
escape = lambda s: s.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")
env = {k: v for k, v in os.environ.items() if k != "DEBUGINFOD_URLS"} | {"HOME": "/nonexistent"} # (nobody's .gdbinit, nothing fetched)

def states(pid):
    try:
        return "".join(open(f"/proc/{pid}/task/{t}/stat").read().rsplit(")", 1)[1].split()[0] for t in os.listdir(f"/proc/{pid}/task"))
    except OSError:
        return "gone"

def runs(pid, s=5):
    """none of its threads is stopped or held, for a while"""
    good, end = 0, time.time() + s
    while good < 10 and time.time() < end:
        good = 0 if set(states(pid)) & set("tTgone") - set("e") else good + 1
        time.sleep(0.02)
    return good == 10

class Source:
    def __init__(self, program, grain, *args, pid=0):
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.view = ["0", "0", "30000", "30000", "1", "", ""]
        said = self.ask("open", T.join([program, grain, *args]))
        self.pid = pid or int(re.search(r"\(pid (\d+)\)", said)[1])
        self.look("can-halt")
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

    def nodes(self):
        return [[unescape(x) for x in l.split(T)] for l in self.ask("index-delta", "0").split(NL) if l.startswith("n" + T)]

    def tab(self, id):
        f = self.ask("files", T.join([escape(id), "1", "halt when"])).rstrip(NL).split(T)
        cells = [[unescape(x) for x in l.split(T)] for l in unescape(f[3]).split(NL) if l]
        return unescape(f[2]), [c[7] for c in cells if len(c) > 7 and c[7]]

    def set(self, id, row, value):
        return self.ask("edit", T.join(["write", escape(self.tab(id)[1][row]), "", value])).startswith("1")

    def command(self, id):
        """what the tab says is to be typed"""
        text = self.tab(id)[0]
        expect("and how it goes on there", "`next` and `step`" in text and "press Space here" in text, text)
        got = re.search(r"^ *(\S*heappopotamus\S* gdb \d+.*)$", text, re.M)
        expect("the tab says what to type", got, text)
        return got[1].split() if got else [hp, "gdb", str(self.pid)]

    def until_halt(self, s=20):
        end = time.time() + s
        while time.time() < end:
            got = self.look()
            if len(got) > 3:
                return got
            time.sleep(0.1)
        expect("halted", False, self.told)

    def end(self):
        self.p.stdin.close()
        self.p.wait()

class Gdb:
    """in no terminal: gdb reads its commands from a pipe. The window goes on asking meanwhile, as it does"""
    def __init__(self, s, command, flags=""):
        self.s, self.flags, self.out = s, flags, b""
        self.p = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
        os.set_blocking(self.p.stdout.fileno(), False)
        self.n = 0
        self.arrived = self.does("")

    def does(self, line, s=60):
        """a command, and what is said until it is through"""
        self.n += 1
        mark = f"=={self.n}=="
        try:
            self.p.stdin.write(f"{line}\necho {mark}\\n\n".encode())
            self.p.stdin.flush()
        except OSError:
            pass
        end, asked = time.time() + s, 0
        while mark.encode() + b"\n" not in self.out and time.time() < end:
            got = self.p.stdout.read()
            self.out += got or b""
            if got == b"" and self.p.poll() is not None:
                break
            if time.time() - asked > 0.3:
                self.s.look(self.flags)
                asked = time.time()
            time.sleep(0.01)
        said, _, self.out = self.out.partition(mark.encode() + b"\n")
        return said.decode(errors="replace")

    def leaves(self):
        self.p.stdin.write(b"quit\n") # (attached to: it lets go of it)
        self.p.stdin.close()
        end = time.time() + 20
        while self.p.poll() is None and time.time() < end:
            time.sleep(0.02)
        return self.p.poll()

# a gdb that never attaches
folder = tempfile.mkdtemp()
with open(os.path.join(folder, "gdb"), "w") as f:
    f.write("#!/bin/sh\nread x\n")
os.chmod(f.name, 0o755)
atexit.register(shutil.rmtree, folder)

scope = 0
try:
    scope = int(open("/proc/sys/kernel/yama/ptrace_scope").read())
except OSError:
    pass
guarded = scope == 1 and os.geteuid() != 0

def ring_of(pid):
    """by which the program can be asked to let somebody in: the tap's"""
    files = [f"/proc/{pid}/fd/{n}" for n in os.listdir(f"/proc/{pid}/fd")]
    return next((f for f in files if "heappopotamus-ring" in os.readlink(f)), "")

def refused(pid):
    """(gdb 15.1 calls it `Inappropriate ioctl for device`, others `Operation not permitted`)"""
    said = subprocess.run(["gdb", "-nx", "-q", "-batch", "-ex", "print $pc != 0", "-p", str(pid)], capture_output=True, text=True, env=env)
    return "ptrace: " in said.stdout + said.stderr and "$1 = " not in said.stdout

def from_halt():
    s = Source(cache, "type")
    end, entry = time.time() + 20, ""
    while time.time() < end:
        s.look()
        entry = next((n[1] for n in s.nodes() if n[1].startswith("type/Entry")), "")
        if entry and "now 1," in s.tab(entry)[0]:
            break
        time.sleep(0.2)
    expect("the cache's type is on the map", entry)
    expect("nothing of gdb before it is halted", "gdb" not in s.tab(entry)[0])
    s.set(entry, 0, "yes")
    s.until_halt()
    s.set(entry, 0, "no")
    s.look("paused halt")
    command = s.command(entry)
    if guarded:
        expect("before it is asked for, no gdb may in", refused(s.pid))
    g = Gdb(s, command, "paused halt")
    expect("it arrives in the call, at its line", re.search(r"entry_new \(key=.*\d+\).*cache\.c:\d+", g.arrived), g.arrived)
    expect("the block is there, with its type", re.search(r"\$block = \(Entry \*\) 0x[0-9a-f]+", g.arrived), g.arrived)
    block = re.search(r"= \(Entry \*\) (0x[0-9a-f]+)", g.does("print $block"))
    expect("and is a value", block)
    # (in the tap still: out of malloc and back in the call)
    expect("up to the caller", "in replace" in g.does("up") or "replace (" in g.does("frame"))
    said = g.does("frame function entry_new") + g.does("finish")
    expect("it goes on from there, unhindered by a stop", block and re.search(r"Value returned.*" + block[1], said, re.S) if block else 0, said)
    expect("what it wrote is there", re.search(r"key = \d+, users = 0", g.does("print *$block")))
    said = g.does("watch -l $block->key") + g.does("continue", 60)
    expect("a watch on it is met", re.search(r"Old value = .*New value = ", said, re.S), said)
    if guarded:
        expect("another gdb is refused all the while", refused(s.pid))
    again = subprocess.run(command, capture_output=True, text=True, env=env, stdin=subprocess.DEVNULL)
    expect("a second one is told so", again.returncode == 1 and "already" in again.stderr, again)
    g.does("delete")
    expect("gdb ends as ever", g.leaves() == 0, g.p.poll())
    expect("and the program goes on", runs(s.pid), states(s.pid))
    s.look("paused halt")
    expect("the window hears of it", any("gdb has gone" in l for l in s.told), s.told)
    expect("the pause goes on, and ends", len(s.look()) == 3, s.told)
    if guarded:
        expect("nobody may in any more", refused(s.pid))
    s.set(entry, 0, "yes")
    expect("it can be halted again", s.until_halt())
    s.end()

def from_block():
    s = Source(cache, "site")
    s.look()
    s.view[5] = next(n[1] for n in s.nodes() if n[1].startswith("site-entry_new/"))
    s.view[4] = "20"
    for _ in range(5):
        s.look()
    # one that stays: held for ever (Entry's `users`), if there is one by now
    end, stays = time.time() + 20, ""
    while not stays and time.time() < end:
        s.look()
        with open(f"/proc/{s.pid}/mem", "rb") as mem:
            for n in s.nodes():
                if n[1].startswith("0x") and n[2].startswith("site-entry_new"):
                    mem.seek(int(n[1], 16) + 4)
                    if mem.read(4) != bytes(4):
                        stays = n[1]
        time.sleep(0.1)
    if not stays: # (those on the map may all be young ones: any does, it is only read)
        stays = next(n[1] for n in s.nodes() if n[1].startswith("0x") and n[2].startswith("site-entry_new"))
    command = s.command(stays)
    expect("with its address", command[-1] == stays, command)
    g = Gdb(s, command)
    expect("the block is there, with its type", f"$block = (Entry *) {stays}" in g.arrived, g.arrived)
    expect("it has the program", "body" in g.does("print *$block"))
    # gdb outlives the command that started it, and then ends. It is heappopotamus that lets the program go on
    os.kill(g.p.pid, signal.SIGKILL)
    g.p.wait()
    time.sleep(0.2)
    s.look()
    expect("the command is killed: gdb still has it, and nobody says that it has gone", set(states(s.pid)) == {"t"} and not any("has gone" in l for l in s.told), (states(s.pid), s.told))
    g.p.stdin.close()
    end = time.time() + 20
    while time.time() < end and not runs(s.pid, 0.5):
        s.look()
    expect("the one that started gdb was killed: it goes on", runs(s.pid), states(s.pid))
    # out of a pause that holds it
    expect("a pause holds it", s.look("paused halt")[3:] == ["halted"] and set(states(s.pid)) == {"t"}, s.told)
    g = Gdb(s, command, "paused halt")
    expect("gdb gets it out of a pause, and the block has its type", f"$block = (Entry *) {stays}" in g.arrived, g.arrived)
    s.look("paused halt")
    expect("and the pause says who has it", s.told[0].endswith("the program was handed to gdb"), s.told)
    expect("gdb ends", g.leaves() == 0)
    expect("and the program goes on, though the map is paused", runs(s.pid), states(s.pid))
    s.end()

def killed_early():
    """the command is killed when the program was given to it, and before gdb is there"""
    s = Source(cache, "site")
    s.set("site-entry_new", 0, "yes")
    s.until_halt()
    s.set("site-entry_new", 0, "no")
    s.look("paused halt")
    command = s.command("site-entry_new")
    p = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env | {"PATH": folder})
    end = time.time() + 10
    while set(states(s.pid)) != {"T"} and time.time() < end:
        pass
    os.kill(p.pid, signal.SIGKILL)
    p.wait()
    time.sleep(0.2)
    expect("it was left stopped for gdb", set(states(s.pid)) == {"T"}, states(s.pid))
    s.look("paused halt")
    expect("the command was killed before gdb came: it goes on", runs(s.pid), states(s.pid))
    # the stop comes only when the command has given up and gone
    ring = ring_of(s.pid)
    os.kill(s.pid, signal.SIGSTOP)
    with open(ring, "r+b") as f:
        f.seek(232) # (TapRing.left)
        f.write(b"\1\0\0\0")
    s.look("paused halt")
    expect("a stop that came too late is taken away", runs(s.pid), states(s.pid))
    s.end()

def from_new():
    """C++: operator new lies between, and the map calls the type without its namespace"""
    s = Source(orders, "site")
    s.set("site-order_new", 0, "yes")
    s.until_halt()
    s.set("site-order_new", 0, "no")
    s.look("paused halt")
    g = Gdb(s, s.command("site-order_new"), "paused halt")
    expect("in C++: at the line, not in operator new", re.search(r"order_new \(.*gdb\.cc:\d+", g.arrived, re.S), g.arrived)
    expect("in C++: the block's type, by its whole name", "$block = (shop::Order<long> *) 0x" in g.arrived, g.arrived)
    expect("in C++: gdb ends, and the program goes on", g.leaves() == 0 and runs(s.pid), states(s.pid))
    s.end()

def halted_at(program, box, *args):
    """halted when one more is allocated there (a chunk: when it is freed), and gdb has it"""
    s = Source(program, "site", *args)
    if box == "chunk": # (the one that stays for a while)
        s.view[4:6] = "20", "site-kept_new"
        s.look()
        s.look()
        box = next(n[1] for n in s.nodes() if n[1].startswith("0x") and n[2].startswith("site-kept_new"))
    end = time.time() + 20
    while not s.tab(box)[1] and time.time() < end:
        s.look()
        time.sleep(0.1)
    s.set(box, 0, "yes")
    s.until_halt()
    s.set(box, 0, "no")
    s.look("paused halt")
    return s, Gdb(s, s.command(box), "paused halt")

def steps_on():
    """the first `next` or `step` goes on in the program's lines: nothing of the tap, nor of the library between, is seen"""
    def go(program, box, commands, *args):
        s, g = halted_at(program, box, *args)
        for command, met in commands:
            said = g.does(command)
            expect(f"{os.path.basename(program)}, {box}, `{command}`", re.search(met, said) and "tap.c" not in said and "rror" not in said, said)
        expect("gdb ends, and the program goes on", g.leaves() == 0 and runs(s.pid), states(s.pid))
        s.end()
    # (malloc's answer is all that was left of its line, or not: either way the next one is next)
    go(steps, "site-note_new", [("next", r"21\t"), ("n", r"22\t"), ("print n->number == number", "= 1"),
                                ("info breakpoints", "^(?:\\(gdb\\) )*No breakpoints"),
                                # into a line that allocates: over malloc, too
                                ("break note_new", "Breakpoint 1"), ("continue", "hit Breakpoint 1|Breakpoint 1, note_new"), ("delete", ""),
                                ("next", r"2[01]\t"), ("step", r"2[12]\t")])
    go(steps, "site-note_new", [("step", r"21\t"), ("step", r"22\t")])
    # a free: only the step frees
    go(steps, "chunk", [("print $block->number", "= 77"), ("next", r"34\t")])
    # what else stops it on the way is told of, and what was typed isn't run then
    s, g = halted_at(cache, "site-entry_new")
    g.does("handle SIGUSR1 stop print pass")
    os.kill(s.pid, signal.SIGUSR1) # (the program has no handler for it)
    said = g.does("next")
    expect("a signal on the way is told of", "SIGUSR1" in said and "before it could step" in said, said)
    g.does("handle SIGUSR1 nopass")
    g.does("signal 0", 5)
    g.leaves()
    s.end()
    # a signal's handler over the tap: it is the program's own
    s, g = halted_at(steps, "site-note_new")
    g.does("handle SIGUSR1 nostop noprint pass")
    g.does("break tick")
    os.kill(s.pid, signal.SIGUSR1)
    said = g.does("continue")
    expect("in a signal's handler", "tick (" in said, said)
    said = g.does("next")
    expect("a step in a signal's handler stays in it", re.search(r"16\t", said), said)
    expect("gdb ends, and the program goes on", g.leaves() == 0 and runs(s.pid), states(s.pid))
    s.end()
    # freed twice: the C library ends it, and gdb shows that
    s, g = halted_at(steps, ".", "twice")
    said = g.does("next")
    expect("freed twice, `next`: what comes of it is told", "SIGABRT" in said, said)
    g.leaves()
    s.end()
    # C++: past operator new. Rust: past what of its library is inlined
    go(orders, "site-order_new", [("next", r"16\t"), ("next", r"17\t")])
    if notes != "-":
        for function, line in ("boxed", 12), ("counted", 19), ("pushed", 27):
            s, g = halted_at(notes, "site-gdb::" + function)
            here = lambda said: re.findall(r"^(?:\(gdb\) )*(\d+)\t", said, re.M)
            expect(f"in Rust, {function}: at its line", str(line) in here(g.arrived), g.arrived)
            said = g.does("next")
            at = here(said)
            expect(f"in Rust, {function}: `next` is in it still, further on", at and line < int(at[-1]) <= line + 3 and "rustc" not in said, said)
            expect("in Rust: gdb ends, and the program goes on", g.leaves() == 0 and runs(s.pid), states(s.pid))
            s.end()

def cannot():
    say = lambda *args: subprocess.run([hp, "gdb", *args], capture_output=True, text=True, env=env, stdin=subprocess.DEVNULL)
    s = Source("/bin/sleep" if os.path.exists("/bin/sleep") else "sleep", "site", "100")
    if guarded:
        got = say(str(s.pid))
        expect("one that allocates nothing can't let gdb in, and that is said", got.returncode == 1 and "hasn't allocated" in got.stderr, got)
    expect("and runs on", runs(s.pid), states(s.pid))
    s.end()
    got = say(str(os.getpid()))
    expect("a program that isn't on the map", got.returncode == 1 and "gdb -p" in got.stderr, got)
    expect("one that isn't there", "no program" in say("999999999").stderr)
    expect("no number", say("me").returncode == 2)

def attached_to():
    """what the README says of a program attached to: nobody is let into it, asked or not, whatever heappopotamus does with it"""
    its = subprocess.Popen([cache], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    atexit.register(its.kill)
    time.sleep(0.5)
    if guarded:
        expect("before it is attached to, no gdb may in", refused(its.pid))
    s = Source(str(its.pid), "site", pid=its.pid)
    def closed(when):
        expect(f"{when}: it has no ring to ask by", not ring_of(its.pid))
        got = subprocess.run([hp, "gdb", str(its.pid)], capture_output=True, text=True, env=env, stdin=subprocess.DEVNULL)
        expect(f"{when}: the command says that it isn't for it", got.returncode == 1 and "gdb -p" in got.stderr, got)
        if guarded:
            expect(f"{when}: no gdb may in", refused(its.pid))
    end = time.time() + 20
    while not any(n[1].startswith("site-entry_new") for n in s.nodes()) and time.time() < end:
        s.look()
        time.sleep(0.2)
    site = next((n[1] for n in s.nodes() if n[1].startswith("site-entry_new")), "site-entry_new")
    expect("attached to", s.tab(site)[1], s.told[:5])
    closed("attached to")
    s.set(site, 0, "yes")
    s.until_halt()
    s.set(site, 0, "no")
    s.look("paused halt")
    expect("halted, no gdb is offered", "gdb" not in s.tab(site)[0], s.tab(site)[0])
    closed("halted")
    s.look()
    s.look()
    expect("it goes on", runs(its.pid), states(its.pid))
    closed("after a halt")
    s.end()
    closed("after heappopotamus")
    expect("and it runs on", runs(its.pid), states(its.pid))

for case in (from_halt, from_block, killed_early, from_new, steps_on, cannot, attached_to):
    if case.__name__ in only or (not only and case != attached_to):
        case()
sys.exit(1 if wrong else 0)
