#!/usr/bin/env python3
"""node_threads.py HEAPPOPOTAMUS NODE: by type, a Node.js program with worker threads (toys/node/shop/threads.js), each with a heap of
its own: each class's number over all of them, what is young as well, and an object's own table counted with it. The threads there from
the beginning, and begun once the map is open; and with a collection that clears pages each time (what is left in those looks like an
object at times: one run in three had one too many). Prints what is wrong, and of a class with a wrong number which objects are too
many or missing, by their `i`, with who holds each and the memory around it; exits 1 if anything is."""
import collections, os, re, shutil, subprocess, sys, tempfile, time

hp, node = map(os.path.realpath, sys.argv[1:3])
shop = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "toys/node/shop")
T, NL = "\t", "\n"
wrong = []


class Session:
    def __init__(self, when, *flags):
        self.state = tempfile.mkdtemp()
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, cwd=shop,
                                  env=dict(os.environ, XDG_STATE_HOME=self.state, XDG_CONFIG_HOME=self.state))
        self.pid = re.search(r"pid (\d+)", self.ask("open", T.join([node, "type", "--expose-gc", *flags, "threads.js", when])))[1]

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        return self.p.stdout.read(int(self.p.stdout.readline().decode().split(T)[1])).decode()

    def look(self):
        self.ask("refresh", NL + T.join(["0", "0", "30000", "30000", "3", "", "150"]))
        lines = [l.split(T) for l in self.ask("index-delta", "0").split(NL)]
        return {f[1].rpartition(":")[2]: f[7] for f in lines if f[0] == "n" and f[1].startswith("type/threads.js:")}

    def until(self, there):
        """the map, once it says so; else as it was at the last"""
        for _ in range(60):
            time.sleep(0.25)
            said = self.look()
            if there(said):
                break
        return said

    def odd(self, name, times):
        """a class's objects whose `i` is not there as often as it should be (times: of each i): what is known of each"""
        kind, rows = "type/threads.js:" + name, []
        for page in range(1, 100):
            f = self.ask("files", T.join([kind, str(page), "values"])).split(T)
            text = f[3] if len(f) > 3 else ""
            its = dict(re.findall(r"\\tf\d+@([^\\]+)\\ti = ([^\\]*)", text))
            new = [("o@" + key, its.get(key, "none"), page) for key in dict.fromkeys(re.findall(r"\\to@([^\\]+)", text))]
            if not new:
                break
            rows += new
        there = collections.Counter(i for _, i, _ in rows)
        said = [f"{len(rows)} rows; missing {[i for i in times if there[i] < times[i]][:9]}"]
        for key, i, page in [r for r in rows if there[r[1]] > times.get(r[1], 0)][:12]:
            self.ask("files", T.join([kind, str(page), "values"]))  # (a row is known by the page that was asked for last)
            panel = self.ask("files", T.join([kind, str(page), "values", "panel", key]))
            at = re.search(r"object/([0-9a-f]+)\.", panel)
            said.append(f"i = {i} at {at and at[1]}: {panel.split(T)[2]!r}")
            try:
                with open(f"/proc/{self.pid}/mem", "rb", 0) as mem:
                    mem.seek(int(at[1], 16) - 64)
                    said.append("from 64 bytes before it: " + mem.read(192).hex(" ", 8))
            except (OSError, TypeError) as e:
                said.append(f"its memory: {e}")
        return NL.join(said)

    def end(self):
        self.p.stdin.close()
        self.p.wait(20)
        shutil.rmtree(self.state)


def count(said, name):
    m = re.search(r"  x([\d,]+)", said.get(name, ""))
    return int(m[1].replace(",", "")) if m else 0


TIMES = {"Tray": {str(i): 4 if i < 200 else 1 for i in range(500)}, "Task": {str(i): 3 for i in range(400)},
         "Fresh": {str(i): 3 for i in range(300)}, "名前": {str(i): 1 for i in range(70)}}
ALL = {"Tray": 500 + 3 * 200, "Task": 3 * 400, "Fresh": 3 * 300, "名前": 70}
for when, *flags in ("now",), ("4000",), ("now", "--compact-on-every-full-gc"):
    s = Session(when, *flags)
    if when != "now":
        said = s.until(lambda m: count(m, "Tray"))
        alone = said.get("Tray", "")
        if count(said, "Tray") != 500 or count(said, "名前") != 70:
            wrong.append(f"before the threads: {said}")
    said = s.until(lambda m: all(count(m, k) == n for k, n in ALL.items()))
    for k, n in ALL.items():
        if count(said, k) != n:
            wrong.append(f"threads {' '.join([when, *flags])}: {k} {n} times: {said.get(k)}{NL}{s.odd(k, TIMES[k])}")
    if "holds" in said.get("Tray", "holds"):
        wrong.append(f"threads {when}: a map's table is counted with it: {said.get('Tray')}")
    s.end()
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
