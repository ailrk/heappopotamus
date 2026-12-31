#!/usr/bin/env python3
"""ends.py HEAPPOPOTAMUS: a program that is killed, crashes or ends by itself is told as gone or ended,
never as having started another in its place (a dead program has no memory either, as one that was
replaced by an exec). Found by the tester. Prints what is wrong; exits 1 if anything is."""
import os, re, resource, shutil, signal, subprocess, sys, tempfile, time

# no core is written by the program crashed here: one holds the environment of whoever runs the tests,
# and lay in this folder to be committed
resource.setrlimit(resource.RLIMIT_CORE, (0, 0))

hp = sys.argv[1]
SLEEP = shutil.which("sleep")  # (not everywhere in /bin)
T, NL = "\t", "\n"
wrong = []
for name, cmd, sig in [("killed (SIGKILL)", [SLEEP, "60"], signal.SIGKILL), ("crashed (SIGSEGV)", [SLEEP, "60"], signal.SIGSEGV),
                       ("ended (SIGTERM)", [SLEEP, "60"], signal.SIGTERM), ("ended by itself", [SLEEP, "1"], None)]:
    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=tempfile.mkdtemp()))

    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        head = p.stdout.readline().decode().rstrip(NL)
        return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

    ask("hello", "3")
    pid = int(re.search(r"pid (\d+)", ask("open", T.join([cmd[0], "site"] + cmd[1:])))[1])
    time.sleep(0.4)
    said = ""
    for i in range(14):
        if i == 2 and sig:
            os.kill(pid, sig)
        said += ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
        time.sleep(0.15)
    if "started another in its place" in said or not ("the program is gone" in said or "the program has ended" in said):
        wrong.append(f"{name}: said {[l.split(T)[-1][:70] for l in said.split(NL) if l.startswith('say') and 'started ' not in l[:20]]}")
    p.stdin.close()
    p.wait(20)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
