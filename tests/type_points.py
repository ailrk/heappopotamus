#!/usr/bin/env python3
"""type_points.py HEAPPOPOTAMUS PROGRAM WALKS PAGES: where a look has a runtime's pages and not its objects, nothing that is said takes
a page for an object: a pointer into one, what may be changed, what nothing points to, the sums, a page asked for before the next
look. PROGRAM: tests/type_pause.c. WALKS, PAGES: tests/by_type_rt.c with -DWITHOUT_PLACES -DWITH_WALK, and with -DWITH_PAGES as well.
Prints what is wrong; exits 1 if anything is."""
import os, re, shutil, subprocess, sys, tempfile, time

hp, program = sys.argv[1:3]
T, NL = "\t", "\n"
ALL = T.join(["0", "0", "30000", "30000", "20", "", "150"])  # near enough to read each chunk
wrong = []


def expect(what, ok, got=""):
    if not ok:
        wrong.append(f"{what}: {str(got)[:500]!r}")


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m[1], m[1]), s)


def escape(s):
    return s.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")


class Session:
    def __init__(self, plugin):
        self.state = tempfile.mkdtemp()
        own = os.path.join(self.state, "heappopotamus")
        os.makedirs(own + "/allocators")
        os.makedirs(own + "/runtimes")
        open(own + "/allocators/fake.spec", "w").write("allocator fakert\ndetect table_put\ndescribe fake\n")
        shutil.copy(plugin, own + "/runtimes/fake.so")
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  env=dict(os.environ, XDG_STATE_HOME=self.state, XDG_CONFIG_HOME=self.state))
        self.ask("open", program + T + "type")
        time.sleep(1)
        self.look("all")
        self.pid = int(re.search(r"pid (\d+)", self.index())[1])

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        return self.p.stdout.read(int(self.p.stdout.readline().decode().split(T)[1])).decode(errors="replace")

    def look(self, flags="", view=ALL):
        return self.ask("refresh", flags + NL + view)

    def index(self, have="0"):
        return self.ask("index-delta", have)

    def page(self, i, tab=""):
        f = self.ask("files", T.join([i, "1"] + ([tab] if tab else []))).rstrip(NL).split(T)
        spans = [[unescape(x) for x in l.split(T)] for l in unescape(f[3]).split(NL) if l] if len(f) > 3 else []
        return unescape(f[2]).split(NL) if len(f) > 2 else [], spans

    def write(self, edit, text):
        f = [unescape(x) for x in self.ask("edit", T.join(["write", escape(edit), "", escape(text)])).split(T)]
        return f[0], f[1].split(T) if len(f) > 1 else [], f[2] if len(f) > 2 else ""

    def end(self):
        self.p.stdin.write(b"quit\t0\n")
        self.p.stdin.close()
        self.p.wait(10)
        shutil.rmtree(self.state)


def said(s, c):
    """what the bytes tab says of the pointer the chunk c begins with"""
    return next((x[5] for x in s.page(c, "bytes")[1] if len(x) > 5 and "pointer to" in x[5]), "")


for plugin in sys.argv[3:5]:
    paged = plugin == sys.argv[4]
    which = "pages" if paged else "objects"
    s = Session(plugin)
    s.ask("grain", "address")
    s.look()
    c = next((l.split(T)[1] for l in s.index().split(NL) if re.match(r"n\t0x[0-9a-f]+\theap/.*\tleads_in$", l)), "none")
    expect(f"{which}, by address: a pointer names the object it leads to", "0x10000100 +8 (64 B," in said(s, c), (c, said(s, c)))
    expect(f"{which}, by address: the sums speak of chunks", "\nstat\theap\tchunks\t" in s.look("all"))

    # by type: only where it leads, never the page's size and how far into it; the sums don't call pages chunks
    s.ask("grain", "type")
    sums = s.look("all")
    if paged:
        expect("by type: a pointer into a page says the address and whose it is",
               re.search(r"pointer to 0x10000108 \([a-z]+\)$", said(s, c)), said(s, c))
        expect("by type: no link to the page as if it were what it leads to", "-> 0x1000" not in NL.join(s.page(c)[0]), s.page(c)[0][:3])
        expect("by type: the sums say that pages are among them, and count no chunks",
               "the pages of a runtime's heap, full or not" in sums and "\nstat\theap\tchunks\t" not in sums, sums[:400])
    else:
        expect("by type, with objects: the pointer names the object", "0x10000100 +8 (64 B," in said(s, c), said(s, c))

    # what is looked for in all of its memory and stands in an object: where it is, and never a page's size and how far into it
    word = str(0x1111111111111111)
    s.ask("find", "20" + T + word)
    time.sleep(0.8)
    for _ in range(60):
        found = [l for l in s.page(".", "found")[0] if re.match(rf"0x10000\S* .* {word} ", l)]
        if found:
            break
        time.sleep(0.1)
        s.look("all")
    expect(f"{which}, by type: a place found in the heap", found and all(("64 B, +" in l) != paged and "4096 B" not in l for l in found), found[:3])

    # nothing of a heap whose objects move is changed: not in an object, not in the room between two, not by an id made up for it
    lines, spans = s.page("0x10000000", "bytes")
    expect(f"{which}, by type: nothing to write with", "not to be changed here" in lines[0] and
           not [x for x in spans if len(x) > 7 and x[7]], lines[0])
    with open(f"/proc/{s.pid}/mem", "rb", 0) as f:
        for at in 0x10000008, 0x10000050:
            f.seek(at)
            was = f.read(1)
            done, _, message = s.write(f"b{at:x}.{was.hex()}~0", "5a")
            f.seek(at)
            expect(f"{which}, by type: 0x{at:x} isn't written", done == "0" and "not to be changed" in message and f.read(1) == was,
                   (done, message))

    # what an object points to is held, also as just seen in pages; what nothing points to is told
    s.look("all")
    s.ask("grain", "site")
    s.look()
    names = {l.split(T)[1]: l.split(T)[7] for l in s.index().split(NL) if re.match(r"n\tsite-", l)}
    expect(f"{which}: what only an object points to is held", "pointed to" not in names.get("site-of_an_object", "pointed to"),
           names.get("site-of_an_object"))
    expect(f"{which}: what nothing points to is told", "none pointed to" in names.get("site-of_nobody", ""), names.get("site-of_nobody"))

    # a page asked for between the change and the next look: none of the map before, nor the runtime's page for an object
    s.ask("grain", "type")
    s.look()
    s.ask("grain", "address")
    for i in "own/Main", "0x10000000":
        lines, _ = s.page(i)
        expect(f"{which}: {i}, asked for before the next look", lines == [""] or "4096 B" not in lines[0] and i != "own/Main", lines[:2])
    s.look()
    expect(f"{which}: and after it the object", " 64 B" in s.page("0x10000000")[0][0], s.page("0x10000000")[0][:1])
    s.end()
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
