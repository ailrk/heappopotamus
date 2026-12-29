#!/usr/bin/env python3
"""replaced.py HEAPPOPOTAMUS BETWEEN.so REPLACED [PYTHON]: what is said of an object is of one moment. BETWEEN (tests/between.c) stops
heappopotamus before one of its readings, the program replaces all its objects, and it goes on: before each reading of a page in turn.
Every number in an object is its own, so two in one panel are of two objects. And in a program that never rests: it is said, line by
line, and not said of what only counts. Prints what is wrong, and with -v how much was looked at."""
import os, re, shutil, subprocess, sys, tempfile, time

hp, between, program = map(os.path.abspath, sys.argv[1:4])
python = sys.argv[4] if len(sys.argv) > 4 and sys.argv[4] != "-v" else None
MARK, BEYOND = "changes while it is read", "Where this leads to changed each time"
wrong, tried = [], []
unescape = lambda s: re.sub(r"\\(.)", lambda m: {"n": "\n", "t": "\t"}.get(m[1], m[1]), s)
escape = lambda s: s.replace("\\", "\\\\").replace("\t", "\\t").replace("\n", "\\n")
numbers = lambda text: set(re.findall(r"(?<![\dx])(1\d{8})(?![\da-f])", text))


class Heappo:
    def __init__(self, grain, *argv, told=True):
        self.at = tempfile.mkdtemp(prefix="replaced-")
        env = dict(os.environ, **{f"XDG_{x}_HOME": self.at for x in ("STATE", "CACHE", "CONFIG")}, PYTHONDONTWRITEBYTECODE="1")
        self.keep = []
        if told:
            for pipe in ("ask", "did"):
                os.mkfifo(f"{self.at}/{pipe}")
                self.keep.append(os.open(f"{self.at}/{pipe}", os.O_RDWR))
            argv += (f"{self.at}/ask", f"{self.at}/did")
            env |= {"BETWEEN": self.at, "LD_PRELOAD": between + (":" + env["LD_PRELOAD"] if env.get("LD_PRELOAD") else "")}
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env)
        self.tab = "values" if grain == "type" else "bytes"
        self.ask("open", "\t".join([argv[0], grain, *argv[1:]]))

    def ask(self, word, body=""):
        data = body.encode()
        self.p.stdin.write(f"{word}\t{len(data)}\n".encode() + data)
        self.p.stdin.flush()
        return self.p.stdout.read(int(self.p.stdout.readline().split(b"\t")[1])).decode(errors="replace")

    def look(self, flags=""):
        self.ask("refresh", flags + "\n" + "\t".join(["0", "0", "300000", "300000", "9", "", "150"]))

    def pages(self):
        said = [line.split("\t") for line in self.ask("index-delta", "0").split("\n")]
        # (a type's box opens on its objects, and has a page all the same)
        return [unescape(f[1]) for f in said if f[0] == "n" and (f[3] == "file" or f[1].startswith("type/"))]

    def page(self, node, key=None, number=1):
        f = self.ask("files", "\t".join([escape(node), str(number), self.tab] + (["panel", escape(key)] if key else []))).rstrip("\n").split("\t")
        self.spans = [s.split("\t") for s in unescape(f[3]).split("\n")] if len(f) > 3 else []
        return unescape(f[2]) if len(f) > 2 else ""

    def panel(self, node, key):
        """an object's fields, with what is opened in them; "read as", under them, is of the same bytes"""
        return self.page(node, key).partition("\nheld by\n")[0]

    def object(self, want):
        """a page and the key of an object on it, whose number is in it"""
        end = time.time() + 30
        while time.time() < end:
            self.look("all")
            for node in self.pages():
                if re.search(want, node) and self.page(node):
                    keys = dict.fromkeys(unescape(s[4]) for s in self.spans if len(s) > 4 and s[4][:1] in ("f", "o", "+"))
                    for key in list(keys)[:80]:
                        panel = self.panel(node, key)
                        if "Session" in panel.split("\n")[0] and len(numbers(panel)) == 1 and panel.count(min(numbers(panel))) > 3:
                            return node, key
            time.sleep(0.3)
        return None, None

    def end(self):
        self.p.stdin.close()
        self.p.wait(20)
        for f in self.keep:
            os.close(f)
        shutil.rmtree(self.at, ignore_errors=True)


def each_reading(what, grain, want, *argv):
    """the objects are replaced before the first reading of an object's panel, then before the second..."""
    h = Heappo(grain, *argv)
    node, key = h.object(want)
    if not node:
        wrong.append(f"{what}: no such object on the map")
        return h.end()

    def at(k):
        open(f"{h.at}/at.new", "w").write(str(k))
        os.rename(f"{h.at}/at.new", f"{h.at}/at")

    at(0)
    h.panel(node, key)
    readings, right, gone = int(open(f"{h.at}/count").read().split()[0]), 0, 0
    # (Python's: names and the like come after, and are nobody's)
    for k in range(1, min(readings, 60) + 1):
        h.look()
        at(k)
        panel = h.panel(node, key)
        if len(numbers(panel)) > 1 and MARK not in panel and BEYOND not in panel:
            wrong.append(f"{what}: replaced before reading {k} of {readings}: {sorted(numbers(panel))} in one: {panel[:600]}")
            break
        right += len(numbers(panel)) == 1
        gone += "gone" in panel
        if MARK in panel or BEYOND in panel:
            wrong.append(f"{what}: replaced once, before reading {k}, and told as if it went on changing: {panel[:600]}")
            break
    if not right and not gone:
        wrong.append(f"{what}: nothing was shown")
    tried.append(f"{what}: {readings} readings, {right} right, {gone} gone")
    h.end()


def without_rest(what, how, marked):
    h = Heappo("type", program, how, told=False)
    node, key = None, None
    end = time.time() + 20
    while not key and time.time() < end:
        h.look("all")
        for node in h.pages():
            if "type/Session" in node:
                h.page(node)
                key = next((unescape(s[4]) for s in h.spans if len(s) > 4 and s[4][:2] == "f0"), None)
                break
        time.sleep(0.2)
    said, slowest = 0, 0
    for _ in range(100 if key else 0):
        began = time.time()
        panel = h.panel(node, key)
        slowest = max(slowest, time.time() - began)
        lines = [l for l in panel.partition("\nread as\n")[0].split("\n") if MARK not in l]
        said += MARK in panel
        if len(numbers("\n".join(lines))) > 1:
            wrong.append(f"{what}: two objects' numbers without a word: {panel[:700]}")
            break
        if not marked and MARK in panel:
            wrong.append(f"{what}: marked, though only a number of its own goes up: {panel[:700]}")
            break
    if not key or (marked and said < 50):
        wrong.append(f"{what}: {said} of 100 say that it changes")
    tried.append(f"{what}: {said} of 100 marked, the slowest {slowest * 1000:.0f} ms")
    h.end()


def second_page(what, how, name):
    """an object of three pages in which nothing leads anywhere, at a cell on its second: the page is read, and then the whole object.
    "read as" is of the first, the fields are of the second"""
    h = Heappo("address", program, how)
    end, found = time.time() + 30, None
    while not found and time.time() < end:
        h.look("all")
        for node in h.pages():
            h.page(node, None, 2)
            for at in {"f1008@" + s[4].partition("@")[2] for s in h.spans if len(s) > 4 and s[4][1:].startswith("1000@")}:
                panel = h.page(node, at, 2)
                if name in panel.split("\n")[0] and len(numbers(panel)) == 1 and "read as" in panel:
                    found = node, at
        time.sleep(0.2)
    if not found:
        wrong.append(f"{what}: no such object on the map")
        return h.end()

    def at(k):
        open(f"{h.at}/at.new", "w").write(str(k))
        os.rename(f"{h.at}/at.new", f"{h.at}/at")

    at(0)
    h.page(*found, 2)
    readings = int(open(f"{h.at}/count").read().split()[0])
    for k in range(1, readings + 1):
        at(k)
        panel = h.page(*found, 2)
        if len(numbers(panel)) != 1 or not numbers(panel.partition("\nread as\n")[2]) or MARK in panel:
            wrong.append(f"{what}: overwritten before reading {k} of {readings}: {sorted(numbers(panel))} in one: {panel[:900]}")
            break
    tried.append(f"{what}: {readings} readings")
    h.end()


second_page("C, a struct of three pages", "wide", "WideSession")
second_page("C, a text of three pages", "text", "char[")
for how in ("new", "place"):
    for grain, want in (("site", "site-session"), ("address", "heap/"), ("type", "type/Session")):
        each_reading(f"C, {how}, by {grain}", grain, want, program, how)
    if python:
        each_reading(f"Python, {how}", "type", r"Session", python, os.path.join(os.path.dirname(__file__), "../toys/replaced.py"), how)
without_rest("all of it all the time", "always", True)
without_rest("a count all the time", "count", False)
print("\n".join(wrong), end="\n" if wrong else "")
if "-v" in sys.argv:
    print("\n".join(tried))
