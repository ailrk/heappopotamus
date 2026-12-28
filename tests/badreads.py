#!/usr/bin/env python3
"""badreads.py HEAPPOPOTAMUS PLUGIN SECONDS NAME PROGRAM [ARG...] [-- NAME PROGRAM [ARG...]]...: programs whose memory can't be
read now and then, or is written over while it is read (PLUGIN: tests/badreads.c, built). Whatever is read, heappopotamus comes
to its end by itself: no crash, no report of the sanitizers, no look that never ends. What it says of such a program isn't asked.

First what once went wrong, each on purpose (python, jvm, node and dotnet, if they are there), and c with many bad reads from
the first on, then reads drawn by numbered seeds, one runtime after another, for so many SECONDS. Prints the first look that
went wrong, and how to see it again:

    BAD="fail 20 7 0" badreads.py HEAPPOPOTAMUS PLUGIN 0 NAME PROGRAM...      that look alone

(what the program does beside it is never quite the same: a look may have to be had some times). With BADREADS_ALL=1 each look
is said, and it goes on after one that went wrong. Exits 1 if any did."""
import os, shlex, shutil, signal, subprocess, sys, tempfile, time

LIMIT = 180  # seconds for one look, which takes some three: other work may be going on beside it
ONCE = {"python": "keys", "jvm": "fields", "node": "type", "dotnet": "pattern"}
# single objects are asked for as well, where there is a name for them
VALUES = {"python": "__main__.Person", "jvm": "Toy$Person", "go": "main.Person", "haskell": "Main.Node", "dotnet": "Zoo.Node"}
AFTER = {"python": 700, "c": 500, "ocaml": 700, "haskell": 1000, "go": 1000, "php": 1000}

hp, plugin, seconds = sys.argv[1], os.path.realpath(sys.argv[2]), float(sys.argv[3])
programs, rest = [], sys.argv[4:]
while rest:
    end = rest.index("--") if "--" in rest else len(rest)
    if end > 1:
        programs.append((rest[0], rest[1:end]))
    rest = rest[end + 1:]
state = tempfile.mkdtemp()
last = os.path.join(state, "last")


def look(name, program, bad, how):
    """one look; what is wrong with it, or nothing"""
    env = dict(os.environ, BAD=bad, BAD_LAST=last, LD_PRELOAD=plugin, XDG_STATE_HOME=state, PYTHONDONTWRITEBYTECODE="1")
    env["ASAN_OPTIONS"] = env.get("ASAN_OPTIONS", "") + ":verify_asan_link_order=0"
    if os.path.exists(last):
        os.remove(last)
    said = open(os.path.join(state, "err"), "w+", errors="replace")
    p = subprocess.Popen([hp, "index", "--after", str(AFTER.get(name, 2500))] + how + program, env=env, stdin=subprocess.DEVNULL,
                         stdout=subprocess.DEVNULL, stderr=said, start_new_session=True)
    try:
        code = p.wait(LIMIT)
        wrong = "" if code in (0, 1) else f"it ended with {code}"
    except subprocess.TimeoutExpired:
        wrong = f"it did not end in {LIMIT} seconds"
        os.killpg(p.pid, signal.SIGKILL)
        p.wait()
    said.seek(0)
    for line in said:
        if "runtime error:" in line or "ERROR: " in line and "Sanitizer" in line or line.startswith("fatal"):
            wrong = (wrong + ": " if wrong else "") + line.strip()
            break
    if not wrong:
        return ""
    read = open(last).read().strip() if os.path.exists(last) else "none was spoilt"
    again = f"BAD={shlex.quote(bad)} tests/badreads.py {hp} {sys.argv[2]} 0 {name} {shlex.join(program)}"
    return f"{name}, {' '.join(how) or 'its map'}: {wrong[:300]}; the last bad read: {read}; again: {again}"


def ways(name):
    return [["--types"], ["--values", VALUES[name]] if name in VALUES else []]


def all_looks():
    given = os.environ.get("BAD")
    if given:
        for name, program in programs:
            for how in ways(name):
                yield name, program, given, how
        return
    for name, program in programs:
        if name in ONCE:
            yield name, program, ONCE[name], ways(name)[name == "python"]
        # (the map of a small C program takes 4 reads, by type 9: what comes late or seldom never comes there)
        for seed in range(8 if name == "c" else 0):
            bad = f"{('change', 'fail')[seed % 2]} {(2, 3)[seed // 4]} {seed + 1} 0"
            yield name, program, bad, ways(name)[seed // 2 % 2]
    until, turn = time.time() + seconds, 0
    while time.time() < until:
        # each runtime in turn; when all have had theirs, the next seed, the other way of asking, other reads
        seed, at = divmod(turn, max(len(programs), 1))
        if not programs:
            return
        name, program = programs[at]
        # (many bad reads at the very beginning, and nothing is read of its heap at all: so seldom, or late, or both)
        bad = f"{('change', 'fail')[seed % 2]} {(20, 200, 5)[seed % 3]} {seed + 1} {(0, 300, 1000, 3000)[seed // 2 % 4]}"
        yield name, program, bad, ways(name)[seed // 2 % 2]
        turn += 1
        if time.time() >= until:
            return


every = os.environ.get("BADREADS_ALL")  # to search with: each look is said, and it goes on after one that went wrong
bad = 0
try:
    for one in all_looks():
        wrong = look(*one)
        bad += bool(wrong)
        if every:
            print(one[0], one[2], " ".join(one[3]), "WRONG" if wrong else "ok", flush=True)
        if wrong:
            print(wrong, flush=True)
            if not every:
                break
finally:
    shutil.rmtree(state, True)
sys.exit(1 if bad else 0)
