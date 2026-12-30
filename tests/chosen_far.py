#!/usr/bin/env python3
"""chosen_far.py HEAPPOPOTAMUS [--attached] PROGRAM: the line of a chosen object to one of 12,000 (tests/chosen_far.c) ends at the thousand that
one is in, also after others before it were freed. --attached: the program runs already. Prints what is wrong."""
import os, re, signal, subprocess, sys, tempfile, time

hp, *attached, program = sys.argv[1:]
running = subprocess.Popen([program]) if attached else None
if running:
    time.sleep(1)
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
unescape = lambda t: re.sub(r"\\(.)", lambda m: {"t": T, "n": NL}.get(m[1], m[1]), t)
escape = lambda t: t.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state, XDG_CACHE_HOME=state))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().decode().split(T)[1])).decode(errors="replace")


def look(chosen=""):
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "30", escape(chosen), "150", ""]))
    names, lines = {}, []
    for row in ask("index-delta", "0").split(NL):
        f = [unescape(x) for x in row.split(T)]
        if f[0] == "n":
            names[f[1]] = f[7]
        elif f[0] == "e":
            lines.append((f[2], f[3]))
    return names, lines


def ends_at(hub, thousand):
    """is the hub's one line to that thousand, within 15 s? What was seen last, if not"""
    end, seen = time.time() + 15, None
    while time.time() < end:
        names, lines = look(hub)
        seen = [names.get(b, b) for a, b in lines if a == hub]
        if len(seen) == 1 and thousand in seen[0]:
            return None
        time.sleep(0.4)
    return f"the line ends at {seen}, not at {thousand}"


said = ask("open", T.join([str(running.pid) if running else program, "type"]))
pid = running.pid if running else int(re.search(r"\(pid (\d+)\)", said)[1])
wrong, hub, end = None, None, time.time() + 40
while not hub and time.time() < end:
    time.sleep(0.3)
    hub = next((i for i in look()[0] if re.match(r"box/[^/]*/Hub\b", i)), None)
if not hub:
    wrong = "the hub has no box"
wrong = wrong or ends_at(hub, "9,001 to 10,000")
if not wrong:
    os.kill(pid, signal.SIGUSR1)
    wrong = ends_at(hub, "7,001 to 8,000")
    wrong = wrong and "2000 before it are freed: " + wrong
p.stdin.close()
p.wait(20)
if running:
    running.kill()
    running.wait()
print(wrong or "", end="")
