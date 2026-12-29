#!/usr/bin/env python3
"""types_age.py HEAPPOPOTAMUS AGED: by type a big heap is read now and then, and the map says how old what it shows is, when it is
old (aged.c: the Ticks tell the true age). Prints what is wrong; exits 1 if anything is."""
import os, re, subprocess, sys, tempfile, time

hp, aged = sys.argv[1:3]
wrong, seen = [], {"old": 0, "new": 0, "paused": set(), "ended": 0}
with tempfile.TemporaryDirectory() as at:
    env = dict(os.environ, XDG_STATE_HOME=at, XDG_CACHE_HOME=at, XDG_CONFIG_HOME=at)
    hippo = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env)

    def ask(word, body=""):
        hippo.stdin.write(f"{word}\t{len(body.encode())}\n{body}".encode())
        hippo.stdin.flush()
        return hippo.stdout.read(int(hippo.stdout.readline().split(b"\t")[1])).decode(errors="replace")

    def look(flags=""):
        """the program's name on the map, and so many Ticks"""
        ask("refresh", flags + "\n0\t0\t300000\t300000\t9\t\t150")
        names = [f[7] for f in (l.split("\t") for l in ask("index-delta", "0").split("\n")) if f[0] == "n" and len(f) > 7]
        root = next((n for n in names if "(pid " in n), "")
        tick = next((re.search(r"x([\d,]+)", n) for n in names if n.startswith("Tick")), None)
        return root, int(tick[1].replace(",", "")) if tick else None

    clock = lambda: time.clock_gettime(time.CLOCK_MONOTONIC)
    ask("open", "\t".join([aged, "type", "200000", "22", at + "/began"]))
    end = clock() + 60
    while clock() < end and not seen["ended"]:
        before = clock()
        root, ticks = look()
        after = clock()
        said = re.search(r"as it was (\d+) s (ago|before it ended)", root)
        if "ended)" in root:
            seen["ended"] = 1
            if said and said[2] == "ago":
                wrong.append(f"it has ended, and is said to be so old now: {root}")
        elif ticks is not None:
            read = float(open(at + "/began").read()) + ticks / 100  # when what is shown was so
            # (told in whole seconds; and the list of chunks may be a look older than the reading)
            if said and not before - read - 2.5 < int(said[1]) < after - read + 0.5:
                wrong.append(f"{after - read:.1f} s old, and said: {root}")
            if not said and before - read > 7:
                wrong.append(f"{after - read:.1f} s old, and nothing said: {root}")
            seen["old" if said else "new"] += 1
            if said and int(said[1]) >= 6 and not seen["paused"]:  # in a pause no time goes by
                for _ in range(3):
                    seen["paused"].add(look("paused")[0])
                    time.sleep(1.1)
        time.sleep(0.4)
    hippo.stdin.close()
    hippo.wait(20)
if not seen["old"] or not seen["new"] or not seen["ended"] or len(seen["paused"]) != 1:
    wrong.append(f"not all was seen: {seen}")
for w in wrong[:10]:
    print(w)
sys.exit(1 if wrong else 0)
