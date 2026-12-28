#!/usr/bin/env python3
"""rows.py HEAPPOPOTAMUS ROWS: by address and by call site a block is of the same type whichever page is opened first:
where the line that made it and a pointer to it say something else, a row of pointers is no row of structs that happens
to be as big (toys/rows.c). Each block's page is the first that is asked of a heappopotamus of its own. Prints what is
wrong; exits 1 if anything is."""
import os, re, subprocess, sys, tempfile, time

hp, toy = sys.argv[1:3]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
wrong = []

# who made it -> what it is; the maker itself: two contradict each other, so only who made it is said
WANT = {"make_few": "struct Session *[4]", "make_many": "struct Session *[1000]", "make_row": "struct Session[250]",
        "make_begun": "struct Visit", "make_counts": "int[2000]", "make_text": "make_text", "make_unsaid": "struct Session[20]",
        "make_pairs": "struct Pair[301]",
        "make_untold": "make_untold", "make_numbers": "make_numbers"}
CROWD = "400000"


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m[1], m[1]), s)


class Program:
    def __init__(self, grain, *crowd):
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  env=dict(os.environ, XDG_STATE_HOME=state))
        self.ask("open", T.join([toy, grain, *crowd]))

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        head = self.p.stdout.readline().decode().rstrip(NL)
        return self.p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

    def box_of(self, maker):
        """the box that the chunk is in which this function made, once all are made"""
        until = time.time() + 20
        while time.time() < until:
            self.ask("refresh", "all" + NL + T.join(["0", "0", "30000", "30000", "20", "", "150"]))
            nodes = [[unescape(x) for x in l.split(T)] for l in self.ask("index-delta", "0").split(NL) if l.startswith("n" + T)]
            made = {n[7].split()[0]: n[2] for n in nodes if n[3] == "chunk" and n[7]}
            for n in nodes: # (of very many the chunks aren't on the map, but their call sites' boxes are)
                if n[3] == "file" and n[1].startswith("site-make"):
                    made.setdefault(n[1][5:].split("/")[0], n[1])
            if "make_numbers" in made:
                return made.get(maker, "")
            time.sleep(0.3)
        return ""

    def says(self, maker):
        """what stands before the address on the chunk's own line"""
        box = self.box_of(maker)
        for number in range(1, 9):
            f = self.ask("files", T.join([box, str(number)])).rstrip(NL).split(T)
            for line in unescape(f[2]).split(NL) if len(f) > 2 else []:
                m = re.match(r"(.*?) *0x[0-9a-f]+  .* B\b", line)
                if m and (maker in line or maker in box):
                    return m[1]
        return "no line of it"

    def end(self):
        self.p.stdin.close()
        self.p.wait(10)


for grain, *crowd in (("address",), ("site",), ("site", CROWD)):
    for maker, want in WANT.items():
        p = Program(grain, *crowd)
        said = p.says(maker)
        p.end()
        if crowd and maker == "make_pairs": # (a pointer may say otherwise yet)
            want = maker
        if said != want:
            wrong.append(f"by {' '.join([grain, *crowd])}, what {maker} made: {said!r}, not {want!r}")

print(NL.join(wrong), end="")
sys.exit(1 if wrong else 0)
