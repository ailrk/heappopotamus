#!/usr/bin/env python3
"""signals.py HEAPPOPOTAMUS: a program that is opened is given all its arguments, however many, the empty ones too, and begins with
no signal ignored and none held back, whatever heappopotamus has and whoever started that: `serve` here is started with three
ignored and one blocked. By what a script's `grep` is given (a shell gives on what it was), and by a script whose endless
writer has to end with its reader. Prints what is wrong; exits 1 if anything is."""
import os, signal, subprocess, sys, tempfile, time

hp = sys.argv[1]
d = tempfile.mkdtemp()
wrong = []
script, ended = os.path.join(d, "script"), os.path.join(d, "ended")
open(script, "w").write(f"#!/bin/sh\nwhile :; do echo a || :; done | head -1\ngrep Sig /proc/self/status > {ended}.1\nmv {ended}.1 {ended}\n"
                        "exec sleep 100\n")
os.chmod(script, 0o755)
for ours in (False, True):
    if os.path.exists(ended):
        os.remove(ended)

    def before():
        if ours:
            for sig in (signal.SIGPIPE, signal.SIGHUP, signal.SIGUSR2):
                signal.signal(sig, signal.SIG_IGN)
            signal.pthread_sigmask(signal.SIG_BLOCK, [signal.SIGTERM])

    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=d), preexec_fn=before)
    body = script.encode()
    p.stdin.write(b"hello\t1\n3open\t%d\n" % len(body) + body)
    p.stdin.flush()
    end = time.time() + 5
    while not os.path.exists(ended) and time.time() < end:
        time.sleep(0.05)
    name = "ignored by who starts it" if ours else "as usual"
    if not os.path.exists(ended):
        wrong.append(f"{name}: `endless | head -1` doesn't end")
    else:
        has = dict(line.split(":") for line in open(ended).read().split("\n") if ":" in line)
        if int(has["SigIgn"], 16) or int(has["SigBlk"], 16):
            wrong.append(f"{name}: ignored {has['SigIgn'].strip()}, blocked {has['SigBlk'].strip()}")
    p.stdin.close()
    p.wait(20)

# its arguments: 200, one with a tab and a line's end in it, the last one empty
given = [str(n) for n in range(198)] + ["a\tb\nc", ""]
open(script, "w").write(f'#!/bin/sh\nprintf "%s|" "$#" "$@" > {ended}.1\nmv {ended}.1 {ended}\nexec sleep 100\n')
os.remove(ended) if os.path.exists(ended) else None
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=dict(os.environ, XDG_STATE_HOME=d))
body = "\t".join([script, "site"] + [a.replace("\t", "\\t").replace("\n", "\\n") for a in given]).encode()
p.stdin.write(b"hello\t1\n3open\t%d\n" % len(body) + body)
p.stdin.flush()
end = time.time() + 5
while not os.path.exists(ended) and time.time() < end:
    time.sleep(0.05)
got = open(ended).read() if os.path.exists(ended) else "nothing"
if got != "|".join(["200"] + given) + "|":
    wrong.append(f"given 200 arguments, it has {got.split('|')[0]}: ...{got[-30:]!r}")
p.stdin.close()
p.wait(20)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
