#!/usr/bin/env python3
"""java_types.py HEAPPOPOTAMUS JAVA CLASSES JAR [FLAG...]: a Java heap by type, where the numbers are known (toys/java/shop, its
classes in CLASSES, its library in JAR), started with these flags. Prints what is wrong; exits 1 if anything is."""
import os, re, shutil, signal, subprocess, sys, tempfile, time

hp, java, classes, jar, *flags = sys.argv[1:]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
wrong = []


def expect(what, ok, got=""):
    if not ok:
        wrong.append(f"{what}: {str(got)[:500]!r}")


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T, "r": "\r"}.get(m[1], m[1]), s)


def histogram(jcmd, pid):
    """how many of each class, and how many bytes, as the JVM says, by our names; what is garbage with the rest"""
    found = {}
    said = subprocess.run([jcmd, str(pid), "GC.class_histogram", "-all"], capture_output=True, text=True).stdout
    for m in re.finditer(r"^\s*\d+:\s+(\d+)\s+(\d+)\s+(\S+)", said, re.M):
        name = m[3].lstrip("[")
        dims = len(m[3]) - len(name)
        if dims:
            name = dict(B="byte", C="char", D="double", F="float", I="int", J="long", S="short", Z="boolean").get(name, name[1:-1])
        name = re.split(r"[/+]0x", name)[0]
        if "$$" in name:
            name = re.match(r".*?\$\$[^$]*", name)[0]
        one = found.setdefault(name + "[]" * dims, [0, 0])
        one[0] += int(m[1])
        one[1] += int(m[2])
    return found


class Session:
    """the window's side of a program that is started here"""

    def __init__(self, *args, grain="", more=()):
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state))
        self.ask("open", T.join([java, grain, "-Xmx256m", *flags, *more, "-cp", f"{classes}:{jar}", *args]))
        self.nodes = {}

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        head = self.p.stdout.readline().decode().rstrip(NL).split(T)
        return self.p.stdout.read(int(head[1])).decode(errors="replace")

    def look(self):
        self.told = self.ask("refresh", NL + T.join(["0", "0", "30000", "30000", "3", "", "150"]))
        self.nodes, self.a, self.edges = {}, {}, {}
        for line in self.ask("index-delta", "0").split(NL):
            f = [unescape(x) for x in line.split(T)]
            if f[0] == "n":
                self.nodes[f[1]] = f[7]
            elif f[0] == "a":
                self.a[f[1], f[2]] = f[3]
            elif f[0] == "e":
                self.edges[f[2], f[3]] = int(f[4])

    def until(self, node):
        for _ in range(150):
            time.sleep(0.2)
            self.look()
            if node in self.nodes:
                return
        expect(f"{node} is on the map", False, list(self.nodes)[:20])

    def files(self, *asked):
        return unescape(self.ask("files", T.join(asked)).split(T)[2])

    def rows(self, kind, page=1):
        """the table of a type's values: a dict for each row"""
        lines = [l for l in self.files(SHOP + kind, str(page), "values").split(NL) if l]
        head = next((i for i, l in enumerate(lines) if l.startswith("#")), None)
        if head is None:
            return []
        at = [(m.start(), m[0]) for m in re.finditer(r"\S+", lines[head])]
        ends = [a for a, _ in at[1:]] + [None]
        return [{name: l[a:e].strip() for (a, name), e in zip(at, ends)} for l in lines[head + 1:] if re.match(r"\d", l)]

    def java_pid(self):
        for pid in subprocess.run(["ps", "-o", "pid=", "--ppid", str(self.p.pid)], capture_output=True, text=True).stdout.split():
            return int(pid)

    def end(self):
        self.p.stdin.write(b"quit\t0\n")
        self.p.stdin.close()
        self.p.wait(20)


SHOP = "type/com.example.shop."


def of_known_numbers(gc):
    """each class of the shop's as often as it was made, before a collection and after one; what it holds; single objects"""
    s = Session("com.example.shop.Shop", *(["gc"] if gc else []))
    s.until(SHOP + "Shop$Order")
    for _ in range(3):
        time.sleep(0.5)
        s.look()
    when = "after a collection" if gc else "never collected"
    for name, count in {"Customer": 300, "Order": 1200, "Item": 3600, "Item[]": 1200, "Level": 3, "$Lambda": 3}.items():
        got = s.nodes.get(f"{SHOP}Shop${name}", "")
        expect(f"{when}: {name}", re.match(rf"Shop\${re.escape(name)}  x{count:,}  ", got), got)
    got = {i for i in s.nodes if "org.tills" in i}
    expect(f"{when}: a class from another jar is a library's", s.nodes and not any(i.startswith("own/org") for i in got), got)
    expect(f"{when}: who refers to whom", (SHOP + "Shop$Order", SHOP + "Shop$Customer") in s.edges, list(s.edges)[:20])
    rows = s.rows("Shop$Customer")
    byname = {r.get("name"): r for r in rows}
    n = next((int(m[1]) for m in (re.fullmatch(r'"customer-(\d+)"', r.get("name", "")) for r in rows) if m), None)
    one = byname.get(f'"customer-{n}"', {})
    expect(f"{when}: a customer's fields by their names", n is not None and {k: one.get(k) for k in ("age", "paid", "id", "door", "loud", "rate", "orders")} ==
           dict(age=str(20 + n % 60), paid=f"{n}.5", id=str(1 << 40 | n), door=str(-n), loud=str(n % 2 == 0).lower(), rate="0.25", orders="4 of them"), (n, one))
    expect(f"{when}: three pages of a hundred", len(rows) == 100 and len(s.rows("Shop$Customer", 3)) == 100 and
           len({r["name"] for k in (1, 2, 3) for r in s.rows("Shop$Customer", k)}) == 300)
    jcmd = os.path.join(os.path.dirname(os.path.realpath(java)), "jcmd")
    if os.path.exists(jcmd) and not any("Shenandoah" in f for f in flags):
        histogram(jcmd, s.java_pid())  # (asking makes some objects itself, the first time)
        time.sleep(1.5)
        theirs = histogram(jcmd, s.java_pid())
        out = subprocess.run([hp, "runtimes"], capture_output=True, text=True).stdout
        expect(f"{when}: the plugin is there", re.search(r"^jvm +Java", out, re.M), out)
        ours = {n: theirs.get(f"com.example.shop.Shop${n}", [0])[0] for n in ("Customer", "Order", "Item", "Item[]")}
        expect(f"{when}: the JVM's own count", ours == {"Customer": 300, "Order": 1200, "Item": 3600, "Item[]": 1200}, ours)
    s.end()


def held():
    """what holds an object and is none itself: a static field, a thread's stack, that of a virtual thread that waits"""
    s = Session("com.example.shop.Waiting")
    s.until(SHOP + "Waiting$InHand")
    time.sleep(1)
    s.look()
    for name, what in (("Held", "the stack of a virtual thread that waits"), ("InHand", "the stack of the thread main"), ("Kept", "Waiting.kept, a static field")):
        spans = unescape(s.ask("files", T.join([SHOP + "Waiting$" + name, "1", "values"])).split(T)[3])
        first = next((f[4] for f in (l.split(T) for l in spans.split(NL)) if len(f) > 4 and f[4].startswith("o@")), "")
        panel = s.files(SHOP + "Waiting$" + name, "1", "values", "panel", first)
        expect(f"{name} is held by {what}", what in panel, (first, panel))
    s.end()


def all_classes():
    """every class there is, with every byte, as the JVM's own histogram has them"""
    jcmd = os.path.join(os.path.dirname(os.path.realpath(java)), "jcmd")
    if not os.path.exists(jcmd) or any("Shenandoah" in f for f in flags):
        return
    p = subprocess.Popen([hp, "index", "--after", "7000", "--types", java, "-Xmx256m", *flags, "-cp", f"{classes}:{jar}", "com.example.shop.Shop", "gc"],
                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, errors="replace")
    time.sleep(3.5)
    pid = subprocess.run(["ps", "-o", "pid=", "--ppid", str(p.pid)], capture_output=True, text=True).stdout.split()
    theirs = histogram(jcmd, pid[0]) if pid else {}
    ours = {}
    for f in (l.split(T) for l in p.communicate()[0].split(NL)):
        if f[0] == "type" and len(f) == 11:
            ours[f[10]] = [int(f[3]) + int(f[5]), int(f[4]) + int(f[6])]
    off = {k: (theirs.get(k), ours.get(k)) for k in set(theirs) | set(ours) if theirs.get(k) != ours.get(k)}
    expect(f"every class as the JVM counts it (theirs, ours; of {len(theirs)})", len(theirs) > 200 and len(off) <= 3, off or len(theirs))


def without_helper():
    """nobody asks the JVM for anything (no jcmd: a runtime alone): what stood in a thread's buffer before the collection is no object"""
    alone = os.path.join(state, "alone")
    shutil.copytree(os.path.join(os.path.dirname(os.path.realpath(hp)), "runtimes"), os.path.join(alone, "runtimes"))
    for f in os.listdir(os.path.dirname(os.path.realpath(hp))):
        if f == os.path.basename(os.path.realpath(hp)) or f.endswith(".so"):
            shutil.copy2(os.path.join(os.path.dirname(os.path.realpath(hp)), f), alone)
    out = subprocess.run([os.path.join(alone, os.path.basename(os.path.realpath(hp))), "index", "--after", "3000", "--types", java, "-Xmx256m", *flags, "-cp",
                          f"{classes}:{jar}", "com.example.shop.Shop", "gc"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, errors="replace",
                         env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state)).stdout
    ours = {f[10]: int(f[3]) + int(f[5]) for f in (l.split(T) for l in out.split(NL)) if f[0] == "type" and len(f) == 11}
    got = {n: ours.get(f"com.example.shop.Shop${n}") for n in ("Customer", "Order", "Item", "Level")}
    expect("without a helper", got == dict(Customer=300, Order=1200, Item=3600, Level=3), got)


def in_the_middle():
    """stopped in the collection that moves all its objects to the old space: they stand there twice, and are counted once"""
    MANY, serial = 600000, any("Serial" in f for f in flags)
    if not serial and not any("Parallel" in f for f in flags):
        return
    young = ["-Xms600m", "-Xmx600m", "-Xmn360m", "-XX:SurvivorRatio=1", "-XX:MaxTenuringThreshold=1", "-XX:InitialTenuringThreshold=1", "-XX:TargetSurvivorRatio=100"]
    young += [] if serial else ["-XX:-UseAdaptiveSizePolicy", "-XX:ParallelGCThreads=1"]
    met = 0
    for turn in range(8):  # (it lasts some milliseconds: not each time it is met)
        log, go = os.path.join(state, f"gc{turn}"), os.path.join(state, f"go{turn}")
        s = Session("com.example.shop.Move", str(MANY), go, more=[*young, f"-Xlog:gc*:file={log}"])
        s.until(SHOP + "Move$Product")
        pid = s.java_pid()
        begun = lambda: open(log).read().count("gc,start")
        ended = lambda: len(re.findall(r"\[gc +\] GC\(\d+\) Pause", open(log).read()))
        first, end = begun(), time.time() + 20
        open(go, "w").close()
        while begun() < first + 2 and time.time() < end:
            pass
        time.sleep(0.003 + 0.002 * (turn % 3))
        os.kill(pid, signal.SIGSTOP)
        time.sleep(0.05)
        inside, numbers = begun() > ended(), set()
        for _ in range(25 if inside else 0):  # (the map rests ten times as long as it read)
            time.sleep(0.2)
            s.look()
            numbers.add((re.search(r"x([\d,]+)", s.nodes.get(SHOP + "Move$Product", "")) or [0, "none"])[1])
        os.kill(pid, signal.SIGCONT)
        s.end()
        if inside:
            met += 1
            expect("in the middle of a collection each object is counted once", numbers == {f"{MANY:,}"}, numbers)
        if met == 2:
            return
    expect("a collection was met in its middle", met, "not in 8 tries")


def at_work():
    """a program that throws away and collects all the time: each type is there in each look, only the leak is growing"""
    s = Session("com.example.shop.Busy", "10")
    s.until(SHOP + "Busy$Session")
    missing, grew = [], set()
    for k in range(80):  # 20 looks; on a busy machine the first ones say the same for long, and growth is known later
        if k >= 20 and SHOP + "Busy$Session" in grew:
            break
        time.sleep(1)
        s.look()
        missing += [(k, n) for n in ("Busy$Product", "Busy$Session") if SHOP + n not in s.nodes]
        expect(f"look {k}: products", "x10,000  " in s.nodes.get(SHOP + "Busy$Product", ""), s.nodes.get(SHOP + "Busy$Product"))
        grew |= {i for i, layer in s.a if layer == "growing"}
    expect("each type in each look", not missing, missing)
    # one that is followed is found again, though collections have been by
    spans = unescape(s.ask("files", T.join([SHOP + "Busy$Product", "1", "values"])).split(T)[3])
    row = next((f[4] for f in (l.split(T) for l in spans.split(NL)) if len(f) > 4 and f[4].startswith("o@")), "")
    way = next((unescape(x) for l in unescape(s.ask("files", T.join([SHOP + "Busy$Product", "1", "values", "panel", row])).split(T)[3]).split(NL)
                for x in l.split(T) if x.startswith("object/")), "")  # (the first way there leads to itself)
    first = s.files(way, "1", "bytes", "panel", "") if way else ""
    time.sleep(4)
    then = s.files(way, "1", "bytes", "panel", "") if way else ""
    number = lambda text: re.search(r"^ *id +\S+ +\S+ +\S+ +(\d+)$", text, re.M)
    expect("a product that is followed is the same one after collections", way and number(first) and number(then) and number(first)[1] == number(then)[1],
           (way, first[:300], then[:300]))
    wavers = any("Shenandoah" in f for f in flags)  # (it moves objects while they are counted: the README says so)
    expect("what leaks is said to be growing, and nothing else of the program's", SHOP + "Busy$Session" in grew and not any(not wavers and i.startswith(SHOP) and
           i != SHOP + "Busy$Session" for i in grew), grew)
    s.end()


def odd():
    """what says itself in words: numbers that are objects, days, collections; fields of one name; what is held by whom"""
    s = Session("com.example.shop.Odd")
    s.until(SHOP + "Odd$All")
    for _ in range(4):
        time.sleep(0.5)
        s.look()
    got = (s.rows("Odd$Dog") or [{}])[0]
    meant = {"Odd$Animal.id": "1", "Odd$Dog.id": "2", "weight": "NaN", "most": "Infinity", "letter": "'ä'", "said": '"wau 🦛 日本"'}
    expect("fields of one name, NaN, letters", all(got.get(k, "").startswith(v) for k, v in meant.items()), got)  # (an emoji is two columns wide)
    spans = unescape(s.ask("files", T.join([SHOP + "Odd$All", "1", "values"])).split(T)[3])
    row = next((f[4] for f in (l.split(T) for l in spans.split(NL)) if len(f) > 4 and f[4].startswith("o@")), "")
    text = s.files(SHOP + "Odd$All", "1", "values", "panel", row)
    said = {m[1]: m[2] for m in re.finditer(r"^ +(\w+) +0x\S+ +\d+ +\S+ +(.*?) *$", text, re.M)}
    meant = dict(power=str(2**140), below=str(-2**70), none="0", price="-12.50", small="0.00123", tiny="1.5E-9", round="1.2E+6",
                 wide="12345678901234567890123.45", day="2024-02-29", time="07:05:09.5", both="1999-12-31T23:59:00",
                 leap="2024-02-29T12:30:15.000001Z", before="1969-12-31T23:59:59Z", took="90.5 s",
                 uuid="00112233-4455-6677-8899-aabbccddeeff", count="-7", open="true", tree="3 of them", sorted="3 of them",
                 set="1 of them", shared="1 of them", queue="5 of them", linked="2 of them", sizes="1 of them", fixed="3 of them",
                 pairs="2 of them", copied="1 of them")
    expect("numbers, days and collections in words", all(said.get(k) == v for k, v in meant.items()),
           {k: (v, said.get(k)) for k, v in meant.items() if said.get(k) != v} or text[:300])
    for field, items in dict(tree=['"a"=1', '"b"=2', '"c"=3'], sorted=["1", "2", "3"], queue=["17", "18", "19", "20", "21"], shared=['"k"=5'],
                             linked=["8", "9"], sizes=["BIG=\"b\""], fixed=["4", "5", "6"], pairs=['"x"=1', '"y"=2'], set=['"only"'], copied=['"one"']).items():
        line = next((i for i, l in enumerate(text.split(NL), 1) if re.match(rf" +{field} +0x", l)), 0)
        spans = unescape(s.ask("files", T.join([SHOP + "Odd$All", "1", "values", "panel", row])).split(T)[3])
        way = next((x for l in spans.split(NL) if l.split(T)[0] == str(line) for x in map(unescape, l.split(T)) if x.startswith("object/")), "")
        # (what is no field of its own has no offset)
        its = re.findall(r"^ +(\S+) {5,}(?!0x)[A-Z]\S* +(.*?) *$", (s.files(way, "1", "bytes", "panel", "") if way else "").split("held by")[0], re.M)
        its = [v if k[0] == "[" else f"{k}={v}" for k, v in its]
        expect(f"the items of `{field}`", (sorted(its) if field == "pairs" else its) == items, (its, way))
    label = s.nodes.get(SHOP + "Odd$Shelf", "")
    expect("what the shelves hold", re.search(r"holds 19[89] KB|holds 20[0-4] KB", label), label)
    expect("and one with nothing but a text holds next to nothing", "KB" not in s.nodes.get(SHOP + "Odd$Empty", "KB"), s.nodes.get(SHOP + "Odd$Empty"))
    s.end()


def never_read():
    """a collector whose heap isn't read: the program is shown by call site, and by type it says why"""
    for grain in ("", "type"):
        s = Session("com.example.shop.Shop", grain=grain, more=["-XX:+UseZGC"])
        for _ in range(12):
            time.sleep(0.5)
            s.look()
        if grain:
            expect("never read: by type it says why", "this collector's heap is not read by type" in s.nodes.get(".", ""), s.nodes.get("."))
        else:
            expect("never read: it opens by call site", any(i.startswith("site-") for i in s.nodes) and not any(i.startswith("type/") for i in s.nodes), list(s.nodes)[:9])
        s.end()


of_known_numbers(False)
of_known_numbers(True)
all_classes()
without_helper()
in_the_middle()
at_work()
odd()
if os.path.exists(os.path.join(classes, "com/example/shop/Waiting.class")):  # (JDK 21 on has them)
    held()
if not flags:
    never_read()
shutil.rmtree(state, ignore_errors=True)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
