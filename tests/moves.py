#!/usr/bin/env python3
"""moves.py HEAPPOPOTAMUS WORD PROGRAM [ARG...]: in a heap whose collector moves its objects, or where another may
take the place of one unseen (Go's, PHP's, a thread's stack), nothing is offered to be changed, on no page, in no tab and no panel, that is said on the page, and a write asked for all the same is refused.
WORD (a pattern) is in the names of that heap's regions ("^V8 heap: ", ".NET GC heap"). What is malloc's can still be changed. Prints
what is wrong; exits 1 if anything is."""
import os, re, subprocess, sys, tempfile, time

hp, word = sys.argv[1], sys.argv[2]
T, NL = "\t", "\n"
wrong = []
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=tempfile.mkdtemp()))


def ask(q, body=""):
    b = body.encode()
    p.stdin.write(f"{q}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip(NL)
    return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)


def read(*asked):
    f = ask("files", T.join(asked)).rstrip(NL).split(T)
    spans = [[unescape(x) for x in l.split(T)] for l in unescape(f[3]).split(NL) if l] if len(f) > 3 else []
    return unescape(f[2]) if len(f) > 2 else "", [x[7] for x in spans if len(x) > 7 and x[7]]


ask("open", T.join([sys.argv[3], "address", *sys.argv[4:]]))
heap, malloc, until, since = [], [], time.time() + 30, 0
# (behind a wrapper malloc isn't watched and gives no chunks: they are not waited for long)
while not (heap and (malloc or time.time() - since > 8)) and time.time() < until:
    since = since if heap else time.time()
    time.sleep(1)
    ask("refresh", NL + T.join(["0", "0", "300000", "300000", "20", "", "150"]))
    nodes = {f[1]: f for f in (l.split(T) for l in ask("index-delta", "0").split(NL)) if f[0] == "n"}

    def within(f, pattern):
        """is one of the boxes it is in called so? (not itself: a C++ function may be called V8Inspector)"""
        while f := nodes.get(f[2]):
            if re.search(pattern, f[7]):
                return True
        return False

    leaves = [f for f in nodes.values() if f[3] == "chunk" or f[1].startswith("map-")]
    heap = [f[1] for f in leaves if within(f, word) or f[1].startswith("map-") and re.search(word, f[7])]
    malloc = [f[1] for f in leaves if f[3] == "chunk" and not within(f, "Stack:") and not within(f, word)]

if not heap:
    wrong.append(f"no part of the heap ({word})")
some = heap[:: max(1, len(heap) // 40)][:40]
for node in some:
    text, edits = read(node, "1", "bytes")
    if edits:
        wrong.append(f"{node}: its page offers {edits[0]}")
    if "not to be changed here" not in text.split(NL)[0]:
        wrong.append(f"{node}: that is not said: {text.split(NL)[0][:120]!r}")
    for tab in [("1",), ("1", "bytes", "panel", "+0"), ("1", "bytes", "panel", "+8")]:
        edits = [e for e in read(node, *tab)[1] if not e.startswith("as:")]
        if edits:
            wrong.append(f"{node} {tab}: offers {edits[0]}")
for box in {nodes[n][2] for n in some if nodes[n][2] in nodes}:
    for tab in ["bytes", "values"]:
        edits = read(box, "1", tab)[1]
        if edits and nodes[box][3] != "dir":
            wrong.append(f"{box} {tab}: offers {edits[0]}")
# by an id made up as an older heappopotamus gave them
if heap:
    at = int(some[0].replace("map-", "").replace("0x", ""), 16)
    raw = open(f"/proc/{re.search(r'pid ([0-9]+)', nodes['.'][7]).group(1)}/mem", "rb")
    raw.seek(at)
    was = raw.read(8)
    # (how many programs the process has been, by which an id ends: a wrapper started this one)
    for execs in range(4):
        done, _, why = [unescape(x) for x in ask("edit", T.join(["write", f"f{at:x}.{was.hex()}~{execs}", "", "x:" + was.hex()])).split(T)][:3]
        if "(exec)" not in why:
            break
    if done != "0" or "not to be changed" not in why:
        wrong.append(f"a write into it: {done} {why!r}")
if malloc and not any(read(node, "1", "bytes")[1] for node in malloc[:20]):
    wrong.append("nothing of malloc's can be changed")
p.stdin.close()
p.wait(20)
print("; ".join(wrong[:6]), end="")
sys.exit(1 if wrong else 0)
