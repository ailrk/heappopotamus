#!/usr/bin/env python3
"""space.py HEAPPOPOTAMUS LOPAN-APP BEAT: in a real window (Xvfb, xdotool; lopan 0.12 or newer) a program is halted by itself at each new
block (tests/beat.c, every 3 s), and Space is pressed once, twice or three times, quickly or not, also while the map's answer is slow. Each
time the program must do what the window says: one Space lets it go on, and that within half a second. Prints what is wrong.
As `space.py serve` it stands between the window and heappopotamus: it writes down what they ask and say, and sets the halt"""
import mmap, os, struct, subprocess, sys, tempfile, threading, time


def between():
    slow, answers_due, lock = float(os.environ["SPACE_SLOW"]), [], threading.Lock()
    p = subprocess.Popen([os.environ["SPACE_HP"], *sys.argv[1:]], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    log = open(os.environ["SPACE_WIRE"], "a", buffering=1)

    def ask(word, body, ours):
        with lock:
            answers_due.append((word, ours))
            p.stdin.write(b"%s\t%d\n" % (word, len(body)) + body)
            p.stdin.flush()

    def halt_set():
        ask(b"files", b"site-rare_new\t1\thalt when", True)
        time.sleep(0.5)
        ask(b"edit", b"write\thalt:1:site-rare_new\t\tyes", True)

    def answers():
        looks, halted = 0, False
        while head := p.stdout.readline():
            body = p.stdout.read(int(head.split(b"\t")[1]))
            word, ours = answers_due.pop(0)
            if ours:
                continue
            if word == b"refresh":
                halted = b"\thalted\t" in body.split(b"\n")[0]
                log.write(f"{time.time():.3f} < {'halted' if halted else ''}\n")
                looks += 1
                if looks == 4:
                    threading.Thread(target=halt_set).start()
            elif halted and word.startswith(b"index"):
                time.sleep(slow)
            sys.stdout.buffer.write(head + body)
            sys.stdout.buffer.flush()
        os._exit(0)

    threading.Thread(target=answers, daemon=True).start()
    while head := sys.stdin.buffer.readline():
        word, size = head.rstrip(b"\n").split(b"\t")[:2]
        body = sys.stdin.buffer.read(int(size))
        if word == b"refresh":
            log.write(f"{time.time():.3f} > {body.split(NL)[0].decode()}\n")
        ask(word, body, False)
    p.stdin.close()
    p.wait()


NL = b"\n"
if "SPACE_HP" in os.environ:
    between()
    sys.exit()

hp, app, beat = (os.path.abspath(a) for a in sys.argv[1:4])
wrong, tried = [], 0


class Window:
    def __init__(self, slow):
        self.dir = tempfile.mkdtemp()
        os.makedirs(self.dir + "/config/lopan")
        with open(self.dir + "/config/lopan/settings", "w") as f:
            f.write("pause program\n")
        self.wire, counts = self.dir + "/wire", self.dir + "/counts"
        for f in (self.wire, counts):
            open(f, "w").close()
        # (it takes a display that is free, and says which)
        r, w = os.pipe()
        self.x = subprocess.Popen(["Xvfb", "-displayfd", str(w), "-screen", "0", "1300x860x24", "-nolisten", "tcp", "-noreset"], pass_fds=[w], stderr=subprocess.DEVNULL)
        os.close(w)
        display = ":" + os.read(r, 20).decode().strip()
        self.env = {k: v for k, v in os.environ.items() if not k.startswith(("LOPAN", "XDG", "WAYLAND"))}
        self.env.update(HOME=self.dir, XDG_STATE_HOME=self.dir + "/state", XDG_CACHE_HOME=self.dir + "/cache", XDG_CONFIG_HOME=self.dir + "/config", DISPLAY=display,
                        SDL_VIDEODRIVER="x11", SDL_RENDER_DRIVER="software", LC_ALL="C.UTF-8", SPACE_HP=hp, SPACE_WIRE=self.wire, SPACE_SLOW=str(slow))
        self.p = subprocess.Popen([app, beat, "--with", os.path.abspath(__file__), "--size", "1300x860", "--", counts], env=self.env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        end = time.time() + 30
        while os.path.getsize(counts) < 4096 and time.time() < end:
            time.sleep(0.05)
        self.mem = mmap.mmap(os.open(counts, os.O_RDONLY), 4096, prot=mmap.PROT_READ)
        time.sleep(3)
        self.key("mousemove", "650", "600")

    def key(self, *what):
        subprocess.run(["xdotool", *what], env=self.env, capture_output=True)

    def count(self, n=0):
        return struct.unpack("QQ", self.mem[:16])[n]

    def stands(self):
        was = self.count()
        time.sleep(0.03)
        return self.count() == was

    def lines(self):
        with open(self.wire) as f:
            return [(float(l[0]), l[1], l[2]) for l in (l.split(" ", 2) for l in f.read().splitlines()) if len(l) == 3]

    def told(self):
        """when the window heard of the next halt, and had it on its map: from its own next question on it says that the program stands"""
        since, end = time.time(), time.time() + 10
        while time.time() < end:
            if any(at > since and way == ">" and "halt" in flags.split() for at, way, flags in self.lines()):
                return True
            time.sleep(0.005)
        return False

    def says(self):
        """does it say that the program stands? (it asks with `halt` for as long)"""
        return "halt" in [flags for _, way, flags in self.lines() if way == ">"][-1].split()

    def end(self):
        self.p.terminate()
        try:
            self.p.wait(20)
        except subprocess.TimeoutExpired:
            self.p.kill()
        self.x.terminate()
        self.x.wait()


for slow in (0, 0.8):
    w = Window(slow)
    for presses, gap in [(1, 0)] + [(n, gap) for n in (2, 3) for gap in (0.05, 0.2, 0.4)]:
        for first in (0.05, 0.6):
            what = f"{presses} x Space, {first} s after it was said, {gap} s between, the map's answer {slow} s late"
            if not w.told():
                wrong.append(f"{what}: the window never said that the program stands")
                w.key("key", "space")
                continue
            time.sleep(first)
            made = w.count(1)
            for i in range(presses):
                w.key("key", "space")
                time.sleep(gap if i < presses - 1 else 0)
            time.sleep(0.5 if presses == 1 else 1.2 + 1.2 * slow)
            stands, says = w.stands(), w.says()
            tried += 1
            # (another block may have been made by now: then it stands at that one)
            if w.count(1) == made and (stands != says or stands != (presses == 2)):
                wrong.append(f"{what}: the window says that it {'stands' if says else 'runs'}, and it {'stands' if stands else 'runs'}")
            for _ in range(8):
                if not w.says() and not w.stands():
                    break
                w.key("key", "space")
                time.sleep(1.3)
    w.end()
print("; ".join(wrong) or ("" if tried > 20 else f"only {tried} tried"), end="")
sys.exit(1 if wrong or tried <= 20 else 0)
