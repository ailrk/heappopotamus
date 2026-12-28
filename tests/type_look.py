#!/usr/bin/env python3
"""type_look.py HEAPPOPOTAMUS PROGRAM WALKS PAGES: by type a look holds a runtime's pages, if its runtime can say them, and not each
object: the map must be the same as without, and the other views must have the objects. WALKS, PAGES: tests/by_type_rt.c built with
-DWITH_WALK, and with -DWITH_PAGES as well. Prints what is wrong; exits 1 if anything is."""
import os, re, shutil, subprocess, sys, tempfile, time

hp, program = sys.argv[1:3]
T, NL = "\t", "\n"
wrong = []


def expect(what, ok, got=""):
    if not ok:
        wrong.append(f"{what}: {str(got)[:500]!r}")


class Session:
    def __init__(self, plugin):
        state = tempfile.mkdtemp()
        own = os.path.join(state, "heappopotamus")
        os.makedirs(own + "/allocators")
        os.makedirs(own + "/runtimes")
        open(own + "/allocators/fake.spec", "w").write("allocator fakert\ndetect table_put\ndescribe fake\n")
        shutil.copy(plugin, own + "/runtimes/fake.so")
        self.state = state
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state))
        self.ask("open", program + T + "type")
        time.sleep(1.5)  # the toy has made what it makes

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        return self.p.stdout.read(int(self.p.stdout.readline().decode().split(T)[1])).decode()

    def look(self, flags="all"):
        said = self.ask("refresh", flags + NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
        return said, self.ask("index-delta", "0")

    def end(self):
        self.p.stdin.write(b"quit\t0\n")
        self.p.stdin.close()
        self.p.wait(10)
        shutil.rmtree(self.state)


def same(index):
    """an index without what differs between two runs of the toy: the program's own line, and what isn't the runtime's (C's chunks)"""
    return [l for l in index.split(NL) if not l.startswith("lopan") and l.split(T)[1:2] not in (["."], ["rest"])]


def objects(index):
    """how many chunks the made-up heap has on the map by address"""
    m = re.search(r"^n\talloc-fakert\t.*, (\d+) chunks", index, re.M)
    return int(m[1]) if m else -1


walks, pages = Session(sys.argv[3]), Session(sys.argv[4])
a, b = walks.look()[1], pages.look()[1]
expect("by type: the same map from pages as from objects", len(same(a)) > 20 and same(a) == same(b),
       [(x, y) for x, y in zip(same(a), same(b)) if x != y][:2] or (len(same(a)), len(same(b))))
expect("by type: the panel doesn't call pages chunks", not re.search("^stat\theap\tchunks", pages.look()[0], re.M))

for grain in "address", "type", "site", "type", "address":
    for s in walks, pages:
        s.ask("grain", grain)
        s.first = s.look()[1]
        time.sleep(0.05)
        s.look()
        s.marks = [l for l in s.ask("index-delta", "1").split(NL) if re.search("\t(new|removed)(\t|$)", l)]
    if grain == "address":
        expect(f"{grain}: each object, as without pages", objects(walks.first) == objects(pages.first) == 64,
               (objects(walks.first), objects(pages.first)))
    else:
        expect(f"{grain}: the same map as without pages", len(same(walks.first)) > 20 and same(walks.first) == same(pages.first),
               [(x, y) for x, y in zip(same(walks.first), same(pages.first)) if x != y][:2])
    expect(f"{grain}, after another view: nothing new, nothing removed", not walks.marks and not pages.marks, (walks.marks[:2], pages.marks[:2]))

# paused, by type, and then by address: the objects are there, too
pages.ask("grain", "type")
pages.look()
pages.look("paused")
pages.ask("grain", "address")
expect("paused by type, then by address: each object", objects(pages.look("paused")[1]) == 64)
pages.look()

# an address asked for by type is found, and it is the object's, not the page's
near = Session(sys.argv[4])
near.look()
maps = open(f"/proc/{int(re.search(r'pid (\d+)', near.look()[1])[1])}/maps").read().split(NL)
lo = next(int(l.split("-")[0], 16) for l in maps if len(l.split()) == 5 and " rw" in l and
          int(l.split()[0].split("-")[1], 16) - int(l.split("-")[0], 16) >= 8192)
hit = near.ask("find", "5" + T + hex(lo + 3 * 128 + 8))
expect("by type: an address finds the object it is in", hex(lo + 3 * 128) in hit and "64 B" in hit, hit)
for s in walks, pages, near:
    s.end()
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
