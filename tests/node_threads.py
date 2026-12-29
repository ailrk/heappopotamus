#!/usr/bin/env python3
"""node_threads.py HEAPPOPOTAMUS NODE: by type, a Node.js program with worker threads (toys/node/shop/threads.js), each with a heap of
its own: each class's number over all of them, what is young as well, and an object's own table counted with it. The threads there from
the beginning, and begun once the map is open; and with a collection that clears pages each time (what is left in those looks like an
object at times: one run in three had one too many). Prints what is wrong; exits 1 if anything is."""
import os, re, shutil, subprocess, sys, tempfile, time

hp, node = map(os.path.realpath, sys.argv[1:3])
shop = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "toys/node/shop")
T, NL = "\t", "\n"
wrong = []


class Session:
    def __init__(self, when, *flags):
        self.state = tempfile.mkdtemp()
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, cwd=shop,
                                  env=dict(os.environ, XDG_STATE_HOME=self.state, XDG_CONFIG_HOME=self.state))
        self.ask("open", T.join([node, "type", "--expose-gc", *flags, "threads.js", when]))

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

    def end(self):
        self.p.stdin.close()
        self.p.wait(20)
        shutil.rmtree(self.state)


def count(said, name):
    m = re.search(r"  x([\d,]+)", said.get(name, ""))
    return int(m[1].replace(",", "")) if m else 0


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
            wrong.append(f"threads {' '.join([when, *flags])}: {k} {n} times: {said.get(k)}")
    if "holds" in said.get("Tray", "holds"):
        wrong.append(f"threads {when}: a map's table is counted with it: {said.get('Tray')}")
    s.end()
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
