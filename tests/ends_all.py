#!/usr/bin/env python3
"""ends_all.py HEAPPOPOTAMUS: closing the map ends the program and all that it started: what a script runs, in the
background, in a session of its own, after the script itself is gone, and one whose parent went first. The same when
heappopotamus is told to end (SIGTERM). And nothing else: not what was there before, not a program only attached to nor
its child. None is left as a zombie meanwhile, and a slow helper of heappopotamus's own holds nothing up. Every program
here is a sleep of a length of its own. Prints what is wrong; exits 1 if anything is."""
import ctypes, os, shutil, signal, subprocess, sys, tempfile, time

hp = sys.argv[1]
SLEEP, TRUE = shutil.which("sleep"), shutil.which("true")  # (not everywhere in /bin)
T, NL = "\t", "\n"
wrong = []
folder = tempfile.mkdtemp()
base = 100000 + os.getpid() % 100000 * 10  # (as seconds: whose sleep it is, by its argument)

def stat_of(pid):
    """state, parent (a program's name is cut to 15 bytes, maybe within a letter)"""
    with open(f"/proc/{pid}/stat", errors="replace") as f:
        return f.read().rsplit(")", 1)[1].split()[:2]

def sleeping(k):
    """the pids of the sleeps of this length"""
    found = []
    for pid in filter(str.isdigit, os.listdir("/proc")):
        try:
            args = open(f"/proc/{pid}/cmdline", "rb").read().split(b"\0")
            state = stat_of(pid)[0]
        except OSError:
            continue
        if args[1:2] == [str(base + k).encode()] and state != "Z":
            found.append(int(pid))
    return found

def until(what, seconds=5):
    end = time.time() + seconds
    while not what() and time.time() < end:
        time.sleep(0.02)
    return what()

def serve(before=""):
    env = dict(os.environ, XDG_STATE_HOME=folder)
    cmd = ["/bin/sh", "-c", before + ' exec "$0" serve', hp] if before else [hp, "serve"]
    return subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env)

def ask(p, word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip(NL)
    return head, p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

def script(name, text):
    path = os.path.join(folder, name)
    with open(path, "w") as f:
        f.write(f"#!{shutil.which('sh')}\n{text}")  # (a sandbox's /bin/sh may be linked statically, and take no tap)
    os.chmod(path, 0o755)
    return path

kinds = [
    ("a script's program", f"{SLEEP} {base + 1}\nexit 0\n"),
    ("one in the background", f"{SLEEP} {base + 1} &\n{SLEEP} {base + 1}\nexit 0\n"),
    ("one in a session of its own", f"setsid {SLEEP} {base + 1} &\nwait\nexit 0\n"),
    ("one whose script is gone", f"setsid {SLEEP} {base + 1} &\nexit 0\n"),
    ("one whose parent went first", f"( ( setsid {SLEEP} {base + 1} & ) & )\n{SLEEP} {base + 1}\nexit 0\n"),
]
others = [subprocess.Popen([SLEEP, str(base + 2)])]  # (somebody else's, by its side)
try:
    for name, text in kinds:
        many = text.count(SLEEP)
        for how in ("closed", "told to end"):
            p = serve(before=f"{SLEEP} {base + 3} &")  # (there before heappopotamus, and its child all the same)
            until(lambda: sleeping(3))
            ask(p, "hello", "3")
            ask(p, "open", T.join([script("start", text), "site"]))
            if not until(lambda: len(sleeping(1)) == many):
                wrong.append(f"{name}: it didn't run")
            ask(p, "refresh", NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
            if len(sleeping(1)) != many:
                wrong.append(f"{name}: a look ended it")
            began = time.time()
            if how == "closed":
                p.stdin.close()
            else:
                p.send_signal(signal.SIGTERM)
            p.wait(20)
            took = time.time() - began
            if sleeping(1):
                wrong.append(f"{name}, {how}: runs on")
            if took > 1:
                wrong.append(f"{name}, {how}: took {took:.1f} s")
            if not sleeping(3):
                wrong.append(f"{name}, {how}: what was there before was ended")
            if not sleeping(2):
                wrong.append(f"{name}, {how}: somebody else's program was ended")
            for k in (1, 3):
                for pid in sleeping(k):
                    os.kill(pid, signal.SIGKILL)
    # there before, but only just: the shell starts it and becomes heappopotamus at once (zsh does so unasked)
    ended = 0
    for _ in range(20):
        subprocess.run(["/bin/sh", "-c", f'{SLEEP} {base + 3} & exec "$0" index --after 20 {SLEEP} {base + 1}', hp],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=dict(os.environ, XDG_STATE_HOME=folder))
        ended += not sleeping(3)
        if sleeping(1):
            wrong.append("index: the program runs on")
        for pid in sleeping(3):
            os.kill(pid, signal.SIGKILL)
    if ended:
        wrong.append(f"what was started just before was ended, {ended} times of 20")
    # another program opened in the same window: the first one's go then
    p = serve()
    ask(p, "hello", "3")
    ask(p, "open", T.join([script("first", kinds[3][1]), "site"]))
    until(lambda: sleeping(1))
    ask(p, "open", T.join([SLEEP, "site", str(base + 4)]))
    if sleeping(1) or not until(lambda: sleeping(4)):
        wrong.append("another opened: the first one's runs on, or the new one doesn't run")
    p.stdin.close()
    p.wait(20)
    if sleeping(4):
        wrong.append("another opened: it runs on after the map is closed")
    # a script that starts many short ones and leaves each: they are waited for, none stands as a zombie
    p = serve()
    ask(p, "hello", "3")
    ask(p, "open", T.join([script("many", f"for i in 1 2 3 4 5 6 7 8 9 10; do ( {TRUE} & ) & done\nwait\n{SLEEP} {base + 1}\nexit 0\n"), "site"]))
    until(lambda: sleeping(1))
    time.sleep(0.2)
    ask(p, "refresh", NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
    left = []
    for pid in filter(str.isdigit, os.listdir("/proc")):
        try:
            state, parent = stat_of(pid)
        except OSError:
            continue
        if state == "Z" and int(parent) == p.pid:
            left.append(pid)
    if left:
        wrong.append(f"{len(left)} zombies after a look")
    p.stdin.close()
    p.wait(20)
    # a helper of heappopotamus's own that is at work, and slow: closing doesn't wait for it, nor leaves it
    specs = os.path.join(folder, "config/heappopotamus/allocators")
    os.makedirs(specs)
    helper = script("helper", f"{SLEEP} {base + 5}\nexit 0\n")
    with open(os.path.join(specs, "slow.spec"), "w") as f:
        f.write(f"allocator slow\ndetect getenv\nhelper {helper}\n")
    os.environ["XDG_CONFIG_HOME"] = os.path.join(folder, "config")
    p = serve()
    ask(p, "hello", "3")
    ask(p, "open", T.join([script("start", kinds[0][1]), "site"]))
    ask(p, "refresh", NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
    if not until(lambda: sleeping(5)):
        wrong.append("the helper didn't run")
    began = time.time()
    p.stdin.close()
    p.wait(20)
    if time.time() - began > 1 or sleeping(5) or sleeping(1):
        wrong.append(f"a helper at work: closing took {time.time() - began:.1f} s, or something runs on")
    # told to end by a signal that comes to another thread than the first
    p = serve()
    ask(p, "hello", "3")
    ask(p, "open", T.join([script("start", kinds[4][1]), "site"]))
    ask(p, "refresh", NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
    until(lambda: sleeping(5) and len(sleeping(1)) == 2)
    threads = [int(t) for t in os.listdir(f"/proc/{p.pid}/task") if int(t) != p.pid]
    began = time.time()
    if not threads or ctypes.CDLL(None).tgkill(p.pid, threads[-1], signal.SIGTERM):
        wrong.append("no other thread to send a signal to")
        p.stdin.close()
    p.wait(20)
    if time.time() - began > 0.5 or sleeping(5) or sleeping(1):
        wrong.append(f"a signal to another thread: ending took {time.time() - began:.1f} s, or something runs on")
finally:
    for k in range(1, 6):
        for pid in sleeping(k):
            os.kill(pid, signal.SIGKILL)
    for o in others:
        o.wait()
print("; ".join(dict.fromkeys(wrong)), end="")
sys.exit(1 if wrong else 0)
