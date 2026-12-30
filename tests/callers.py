#!/usr/bin/env python3
"""callers.py HEAPPOPOTAMUS PROGRAM ARGS...: PROGRAM run to its end with a tap that finds each allocation's callers by its rules and by
backtrace (TAP_BOTH_WAYS, src/tap_walk.c), and ends it where they differ. Prints what is wrong: a difference, the program not at its end,
or that hardly any were found by the rules, as then nothing was compared."""
import glob, os, re, subprocess, sys, tempfile, time

hp, *program = sys.argv[1:]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=state))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip(NL)
    return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")


def said():
    return "".join(open(f, errors="replace").read() for f in glob.glob(state + "/heappopotamus/*.log"))


ask("hello", "3")
ask("open", T.join([program[0], "site", *program[1:]]))
end = time.time() + 120
while time.time() < end and not re.search(r"^walks", said(), re.M):
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
    time.sleep(0.2)
time.sleep(0.2)
text = said()
p.stdin.close()
p.wait(20)
walks = re.search(r"^walks: (\d+) by the rules, (\d+) in full$", text, re.M)
if "walks differ" in text:
    print(text[text.index("walks differ"):][:900], end="")
elif not walks or "done" not in text:
    print(f"it didn't come to its end: {text[-300:]!r}", end="")
elif int(walks[1]) < 4 * int(walks[2]):
    print(f"hardly any by the rules: {walks[0]}", end="")
elif re.search(r"\b[0-4]?\d of 100 libraries", text):
    print(f"the libraries didn't call from one address, so nothing was tried by them: {text[-200:]!r}", end="")
