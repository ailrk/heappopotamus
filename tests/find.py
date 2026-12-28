#!/usr/bin/env python3
"""find.py HEAPPOPOTAMUS TOY: lopan's `find` (docs/remote.md, "Finding what is not on the map"): the flag
is said at `open`; a chunk is found by its address (with 0x and without), by an address inside it (said
so in WHERE), by its address's end; a call site by a part of its name, case aside, and by address a
region; MORE says when there are more than MAX; what is not there finds nothing. And what was found,
selected, is brought with what it is in. Prints what is wrong; exits 1 if anything is."""
import os, subprocess, sys, tempfile, time

hp, toy = sys.argv[1], sys.argv[2]
T, NL = "\t", "\n"
wrong = []
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=tempfile.mkdtemp()))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode().rstrip(NL)
    return head.split(T)[0], p.stdout.read(int(head.split(T)[1])).decode(errors="replace")


def view(sel=""):
    return NL + T.join(["0", "0", "30000", "30000", "0.05", sel, "150"])


def find(words, most=10):
    st, body = ask("find", f"{most}{T}{words}")
    lines = body.split(NL)
    hits = [l.split(T) for l in lines[1:]]
    # the last row offers to look for the words in the memory itself, and is no place that was found
    if not hits or len(hits) > most or hits[-1][1] != f'"{words}" in all of its memory':
        wrong.append(f"{words!r}: no row to look for it in all of the memory: {hits[-1:]}")
    return st, lines[0], [h for h in hits if not h[1].endswith(" in all of its memory")]


def index():
    ask("refresh", view())
    return ask("index-delta", "0")[1].split(NL)


_, opened = ask("open", toy + T + "site")
if "find" not in opened.split(T)[2].split():
    wrong.append(f"`find` is not among the flags of open: {opened!r}")
time.sleep(1.5)
nodes = index()
# a chunk of list_push that is not on the map (far out, no chunk is): from the same heap by address
ask("grain", "address")
ask("refresh", NL + T.join(["0", "0", "30000", "30000", "3", "", "150"]))
chunks = [l.split(T) for l in ask("index-delta", "0")[1].split(NL) if l.startswith("n" + T + "0x") and l.endswith(T + "list_push")]
ask("grain", "site")
nodes = index()
if not chunks:
    wrong.append("no chunk of list_push to look for")
else:
    cid = chunks[len(chunks) // 2][1]
    addr = int(cid, 16)
    if any(l.split(T)[1] == cid for l in nodes if l.startswith("n" + T)):
        wrong.append("the chunk to look for is on the map already")
    for words, what in [(cid, "its address"), (cid[2:], "its address without 0x"), (cid.upper().replace("0X", "0x"), "in capitals")]:
        st, more, hits = find(words)
        if st != "ok" or more != "0" or not hits or hits[0][:3] != [cid, "list_push", "chunk"] or "inside" in hits[0][3]:
            wrong.append(f"a chunk by {what} ({words}): {st} {more} {hits[:2]}")
    st, more, hits = find(hex(addr + 9))
    if not hits or hits[0][0] != cid or f"{hex(addr + 9)} is inside it, at +9" not in hits[0][3]:
        wrong.append(f"an address inside a chunk: {hits[:2]}")
    st, more, hits = find(cid[-5:])
    if cid not in [h[0] for h in hits] or any(not h[0].endswith(cid[-5:]) for h in hits):
        wrong.append(f"a chunk by its address's end ({cid[-5:]}): {hits[:3]}")
    st, more, hits = find(cid[-3:], 3)
    if more != "1" or len(hits) != 2:
        wrong.append(f"more than MAX: MORE is {more} with {len(hits)} of 3, the last for the memory")
    # found and selected: it comes, with the bucket and the site it is in
    ask("refresh", view(cid))
    ask("refresh", view(cid))
    got = {l.split(T)[1]: l.split(T)[2] for l in ask("index-delta", "0")[1].split(NL) if l.startswith("n" + T)}
    if cid not in got or got.get(got.get(cid, "")) != "site-list_push":
        wrong.append(f"selected, the chunk found is not brought with what it is in: {got.get(cid)}")
st, more, hits = find("LIST_pu")
if [h[:3] for h in hits] != [["site-list_push", "list_push", "dir"]] or "chunks" not in hits[0][3]:
    wrong.append(f"a call site by a part of its name: {hits}")
st, more, hits = find("no such thing")
if st != "ok" or more != "0" or hits:
    wrong.append(f"what is not there: {st} {more} {hits}")
st, more, hits = find("heap")
if hits:
    wrong.append(f"by site, a region is not on the map and is found: {hits}")
ask("grain", "address")
index()
st, more, hits = find("heap")
if not hits or hits[0][:2] != ["heap", "[heap]"]:
    wrong.append(f"by address, the heap by its name: {hits}")
st, more, hits = find("list_push")
if hits:
    wrong.append(f"by address, a call site is not on the map and is found: {hits}")
p.stdin.close()
p.wait(20)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
