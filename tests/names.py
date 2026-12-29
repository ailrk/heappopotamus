#!/usr/bin/env python3
"""names.py HEAPPOPOTAMUS TOYS CC DIR: a C program whose files have types of the same names, and not the same types (toys/names.c): each
is read by its own file's, a value of each is written and is what the program has then. Prints what was wrong; exits 1 if anything was."""
import os, re, shutil, subprocess, sys, tempfile, time

hp, toys, cc, folder = sys.argv[1:5]
T, NL = "\t", "\n"
wrong = []


def unescape(t):
    return re.sub(r"\\(.)", lambda m: {"t": T, "n": NL}.get(m[1], m[1]), t)


class Session:
    def __init__(self, program, *args):
        self.state = tempfile.mkdtemp()
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  env=dict(os.environ, XDG_STATE_HOME=self.state, XDG_CONFIG_HOME=self.state))
        self.ask("open", T.join([program, "type", *args]))
        time.sleep(1)
        for _ in range(3):
            self.ask("refresh", NL + T.join(["0", "0", "30000", "30000", "2", "", "150"]))
            time.sleep(0.3)
        self.nodes = [[unescape(x) for x in l.split(T)] for l in self.ask("index-delta", "0").split(NL) if l.startswith("n" + T)]

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        return self.p.stdout.read(int(self.p.stdout.readline().decode().rstrip(NL).split(T)[1])).decode()

    def boxes(self, name):
        """the types of that name: how it is counted -> its box"""
        return {n[7].split("  ")[1]: n[1] for n in self.nodes if n[1].startswith("type/") and n[7].startswith(name + "  ")}

    def values(self, box):
        back = self.ask("files", T.join([box, "1", "values"])).rstrip(NL).split(T)
        return (unescape(back[2]), [[unescape(f) for f in x.split(T)] for x in unescape(back[3]).split(NL) if x]) if len(back) > 3 else ("", [])

    def end(self):
        self.p.stdin.write(b"quit\t0\n")
        self.p.stdin.close()
        self.p.wait(10)
        shutil.rmtree(self.state, ignore_errors=True)


for level in ("-O0", "-O2"):
    program, truth = os.path.join(folder, "names"), os.path.join(folder, "names.says")
    subprocess.run([cc, "-g", level, *[os.path.join(toys, f"names{x}.c") for x in ("", "_other", "_hidden")], "-o", program], check=True)

    def expect(what, true, shown=""):
        if not true:
            wrong.append(f"{cc} {level}: {what}: {str(shown)[:300]!r}")

    s = Session(program, truth)
    has = {n: s.boxes(n) for n in ("node", "list", "job", "owner", "hidden")}
    for name, counts in (("node", {"x5", "x7"}), ("list", {"x5", "x7"}), ("job", {"x6", "x9"}), ("owner", {"x8"})):
        expect(f"{name}: so many boxes", set(has[name]) == counts, has[name])
    expect("what owners have", "x8" in has["hidden"], has["hidden"])
    for name, count, row in (("node", "x5", r"^0x\S+ +11 +1\.5$"), ("node", "x7", r"^0x\S+ +2\.5 +22$"), ("job", "x6", r"^0x\S+ +Busy +61$"),
                             ("job", "x9", r"^0x\S+ +Shut +91$"), ("hidden", "x8", r"^0x\S+ +500 +3$")):
        text, _ = s.values(has[name].get(count, ""))
        expect(f"the values of {name} {count}", re.search(row, text, re.M), text)
    for count, field, value, said in (("x5", "y", "4.25", "node 11 4.25"), ("x7", "x", "77", "node of the other 77 2.5")):
        box = has["node"].get(count, "")
        text, spans = s.values(box)
        cell = next((x for x in spans if len(x) > 7 and x[7] and x[5].startswith(field + " = ")), None)
        done = s.ask("edit", T.join(["write", cell[7], "", value])) if cell else "nothing to write in"
        # (the program writes its file anew again and again, and may be slow)
        for _ in range(50):
            time.sleep(0.1)
            there = open(truth).read()
            if said + NL in there:
                break
        expect(f"{field} of node {count} written", said + NL in there, (done, there))
        expect(f"{field} of node {count} read back", re.search(rf"^0x\S+ .*{re.escape(value)}", s.values(box)[0], re.M), s.values(box)[0])
    s.end()
    rows = [l.split(T) for l in subprocess.run([hp, "index", "--after", "700", "--types", program], capture_output=True, text=True, timeout=60).stdout.split(NL)]
    lists = sorted((r[8], int(r[3]), int(r[4])) for r in rows if r[0] == "type" and r[8] in ("int[]", "float[]"))
    expect("lists of numbers by a name of two meanings", lists == [("float[]", 1, 120), ("int[]", 1, 160)], lists)
    lists = [int(r[3]) for r in rows if r[0] == "type" and r[8] == "struct node *[]"]
    expect("lists of pointers to a node, with const and without", lists == [2], lists)

print("; ".join(wrong)[:4000], end="")
sys.exit(1 if wrong else 0)
