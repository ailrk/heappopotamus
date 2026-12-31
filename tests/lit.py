#!/usr/bin/env python3
"""lit.py HEAPPOPOTAMUS PROGRAM PLAIN: what is chosen in one grain is marked in the next (`lit`, lopan's docs/remote.md), and a grain that
can't be had says what is missing (toys/bank.c, built with -g and without). Prints what is wrong; exits 1 if anything is."""
import os, re, subprocess, sys, tempfile, time

hp, program, plain = sys.argv[1:4]
T, NL = "\t", "\n"
wrong = []


def expect(what, true, shown=""):
    if not true:
        wrong.append(f"{what}: {str(shown)[:500]!r}")


class Session:
    def __init__(self, program, grain):
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=dict(os.environ, XDG_STATE_HOME=tempfile.mkdtemp()))
        self.opened = self.ask("open", os.path.abspath(program) + T + grain).split(T)
        time.sleep(1)
        self.look()

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        return self.p.stdout.read(int(self.p.stdout.readline().decode().rstrip(NL).split(T)[1])).decode()

    def look(self, sel=""):
        for _ in range(2):
            self.ask("refresh", NL + T.join(["0", "0", "30000", "30000", "2", sel, "150"]))
        rows = [l.split(T) for l in self.ask("index-delta", "0").split(NL)]
        self.nodes = {f[1]: f[7] for f in rows if f[0] == "n"}
        self.up = {f[1]: f[2] for f in rows if f[0] == "n"}
        self.lit = {f[1]: float(f[3]) for f in rows if f[0] == "a" and f[2] == "lit"}

    def grain(self, name, chosen):
        self.look(chosen)
        self.ask("grain", name + T + chosen)
        self.look()

    def end(self):
        self.p.stdin.write(b"quit\t0\n")
        self.p.stdin.close()
        return self.p.wait(20)


s = Session(program, "")
expect("the flag, the richest first, nothing missing", "lit" in s.opened[2].split() and s.opened[3].startswith("type ") and s.opened[4:5] == [""], s.opened)
expect("nothing is lit at first", not s.lit, s.lit)
account = next((i for i, n in s.nodes.items() if n.startswith("Account  ")), "")
s.grain("site", account)
expect("a type's chunks by call site: its maker's box is all of it, and no other", s.lit.get("site-account_new") == 1 and not any(i.startswith("site-") and not i.startswith("site-account_new") for i in s.lit), s.lit)
expect("the blocks in it, too", any(i.startswith("site-account_new/") for i in s.lit), s.lit)
s.grain("address", "site-account_new")
heap = s.lit.get("heap", 0)
expect("by address it is a part of the heap", 0.02 < heap < 0.9 and set(i.split("/")[0] for i in s.lit if not i.startswith("0x")) == {"heap"}, s.lit)
s.grain("type", "site-account_new")
expect("nothing selected since: the id of a cut further back stands for what it did", s.lit.get(account) == 1 and 0 < s.lit.get(s.up[account], 0) < 1 and len(s.lit) == 2, s.lit)
s.grain("site", s.up[account])
expect("a box of types: the makers of all in it", {i for i in s.lit if "/" not in i and i.startswith("site-")} == {"site-account_new", "site-branch_new", "site-customer_new", "site-payment_new"}, s.lit)
s.grain("shape", "site-branch_new")
expect("in a shape", s.lit.get("site-branch_new") == 1, s.lit)
s.grain("site", "")
expect("nothing chosen, nothing lit", not s.lit, s.lit)
s.grain("address", "no/such box")
expect("an id nobody knows", not s.lit and s.nodes, s.lit)
expect("it ends as it should", s.end() == 0)
s = Session(plain, "type")
expect("what can't be had, and what would make it possible", s.opened[3] == "site address shape" and re.match(r"type build the program with .*-g", s.opened[4]), s.opened)
s.end()
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
