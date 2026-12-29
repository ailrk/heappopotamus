#!/usr/bin/env python3
"""jvm_shift.py HEAPPOPOTAMUS PLUGIN JAVA...: the JVM's word for how big its regions are is one that can't be (PLUGIN:
tests/badreads.c, built; JAVA: toys/java/Toy.java with -XX:+UseG1GC). Once or twice: its heap is read by type all the same, a look or
two later. Each time: the map says that it isn't read, and why. Prints what is wrong; exits 1 if anything is."""
import os, shutil, subprocess, sys, tempfile, time

hp, plugin, java = sys.argv[1], os.path.realpath(sys.argv[2]), sys.argv[3:]
T, NL = "\t", "\n"
WHY = "how its addresses are kept can't be right"
wrong = []


def looks(bad, grain, until):
    """what the looks say, one after another, up to the one that says it; and if a bad number was read at all"""
    state = tempfile.mkdtemp()
    last = os.path.join(state, "last")
    env = dict(os.environ, BAD=bad, BAD_LAST=last, LD_PRELOAD=plugin, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state)
    env["ASAN_OPTIONS"] = env.get("ASAN_OPTIONS", "") + ":verify_asan_link_order=0"
    err = open(os.path.join(state, "err"), "w+", errors="replace")
    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=err, env=env)

    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        return p.stdout.read(int(p.stdout.readline().split(b"\t")[1])).decode(errors="replace")

    ask("open", T.join([java[0], grain, *java[1:]]))
    said = ""
    for _ in range(40):
        time.sleep(0.5)
        said = ask("refresh", NL + T.join(["0", "0", "30000", "30000", "3", "", "150"])) + ask("index-delta", "0")
        if until in said:
            break
    p.stdin.write(b"quit\t0\n")
    p.stdin.close()
    p.wait(30)
    err.seek(0)
    broke = next((l.strip() for l in err if "runtime error:" in l or "ERROR: " in l), "")
    spoilt = os.path.exists(last) and "a shift is another" in open(last).read()
    shutil.rmtree(state, True)
    if broke:
        wrong.append(f"{bad}, {grain}: {broke[:300]}")
    if not spoilt:
        wrong.append(f"{bad}, {grain}: no bad number was read: this shows nothing")
    if until not in said:
        wrong.append(f"{bad}, {grain}: {until!r} is never said; the last look: {said[:400]!r}")


looks("grain", "type", "Toy$Person")
looks("grains", "type", WHY)
looks("grains", "", WHY)  # (nobody asked for it by type: it is by call site then, and the log says why)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
