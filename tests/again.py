#!/usr/bin/env python3
"""again.py HEAPPOPOTAMUS AGAIN [attached]: what the C library does by entering its own functions again (tests/again.c) is one call:
nothing is freed twice that wasn't, each block is counted once, at the place that made it; and what is really freed twice is met, by
the same call at once, or long after. `attached`: programs that run already (needs the rights). Prints what is wrong; exits 1 if
anything is."""
import os, re, signal, subprocess, sys, time

hp, again = sys.argv[1:3]
attached = "attached" in sys.argv[3:]
T, NL = "\t", "\n"
wrong = []
unescape = lambda s: re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m[1], m[1]), s)
escape = lambda s: s.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")

class Source:
    def __init__(self, *args, begun=False): # (begun: it does what it does already when it is attached to)
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.its = subprocess.Popen([again, *args], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) if attached else None
        time.sleep(0.3 if attached else 0)
        for _ in range(2 if begun else 0):
            self.its.send_signal(signal.SIGUSR1)
            time.sleep(0.2)
        said = self.ask("open", T.join([str(self.its.pid), "site"] if attached else [again, "site", *args]))
        self.pid = self.its.pid if attached else int(re.search(r"\(pid (\d+)\)", said)[1])
        self.look("can-halt")
        time.sleep(0.3)
        if not begun:
            self.signal()
        time.sleep(0.2)

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        return self.p.stdout.read(int(self.p.stdout.readline().decode().split(T)[1])).decode(errors="replace")

    def look(self, flags=""):
        return [unescape(x) for x in self.ask("refresh", flags + NL + T.join(["0", "0", "30000", "30000", "1", "", ""])).split(NL)[0].split(T)]

    def looks(self, s):
        """why it was halted within s seconds; empty: it wasn't"""
        end = time.time() + s
        while time.time() < end:
            got = self.look()
            if len(got) > 3:
                return got[4]
            time.sleep(0.03)
        return ""

    def signal(self):
        os.kill(self.pid, signal.SIGUSR1)

    def names(self):
        return {unescape(f[1]): unescape(f[7]) for f in (l.split(T) for l in self.ask("index-delta", "0").split(NL)) if f[0] == "n"}

    def set(self, id=".", row=0, value="yes"): # (row 0 of the whole: a block is freed twice)
        cells = unescape(self.ask("files", T.join([escape(id), "1", "halt when"])).rstrip(NL).split(T)[3]).split(NL)
        cells = [c[7] for c in ([unescape(x) for x in l.split(T)] for l in cells if l) if len(c) > 7 and c[7]]
        if len(cells) <= row or self.ask("edit", T.join(["write", escape(cells[row]), "", value])).split(T)[0] != "1":
            wrong.append("it can't be asked for")

    def end(self):
        self.p.stdin.close()
        self.p.wait()
        if attached:
            self.its.kill()
            self.its.wait()

for mode, place, count in (("threads", "first_made", 10), ("realloc", "by_realloc", 21), ("first", "grown", 3)):
    s = Source(mode)
    s.set()
    s.signal()
    why = s.looks(2)
    if why:
        wrong.append(f"{mode}: halted, and nothing was freed twice ({why})")
    else:
        name = s.names().get(f"site-{place}", "")
        if not re.search(rf"\b{count} chunk", name):
            wrong.append(f"{mode}: {place} has {count} ({name or sorted(s.names().values())[:8]})")
    s.end()
s = Source("realloc")
s.look()
s.set("site-by_realloc", 1, "25") # (at most 22 live)
s.signal()
why = s.looks(2)
if why:
    wrong.append(f"realloc: each block is counted once ({why})")
s.end()
if attached: # (events are lost there, on most machines; the tap's never are)
    s = Source("fast", begun=True)
    s.look()
    time.sleep(1)
    s.set()
    why = s.looks(8)
    if why:
        wrong.append(f"fast: halted, and nothing was freed twice ({why})")
    s.end()
# (88: kept aside when it is freed; 3,000: given back to the rest of the heap; a megabyte: a mapping of its own)
for size in ("88", "3000", "1000000"):
    s = Source("loop", size)
    s.set()
    s.signal()
    why = s.looks(3)
    if not why.endswith("is freed a second time"):
        wrong.append(f"{size} B freed twice by the same call: that is met ({why})")
    s.end()
for _ in range(2):
    s = Source("later")
    s.set()
    s.signal()
    why = s.looks(0.5)
    s.signal()
    why = why or s.looks(2)
    if why:
        wrong.append(f"later: halted before it was freed twice ({why})")
    s.signal()
    why = why or s.looks(3)
    if not why.endswith("is freed a second time"):
        wrong.append(f"freed again after blocks were made at new places: that is met ({why})")
    s.end()
print("; ".join(dict.fromkeys(wrong)), end="")
sys.exit(bool(wrong))
