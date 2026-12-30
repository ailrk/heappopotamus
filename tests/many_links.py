#!/usr/bin/env python3
"""many_links.py HEAPPOPOTAMUS PROGRAM: a page with thousands of links, of a program with many objects (tests/many_links.c), is
answered: each link asked anew for a list of all chunks and kept it, until there was no more room and heappopotamus ended.
Prints what is wrong."""
import os, re, subprocess, sys, tempfile, time

hp, program = sys.argv[1:3]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
unescape = lambda t: re.sub(r"\\(.)", lambda m: {"t": T, "n": NL}.get(m[1], m[1]), t)
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                     env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state, XDG_CACHE_HOME=state))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    head = p.stdout.readline().decode()
    if not head:
        print(f"it ended at `{word} {body[:60]}`: {p.stderr.read().decode()[-200:]}", end="")
        sys.exit(1)
    return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")


ask("open", f"{program}\ttype")
# (built with the sanitizers, as `just test` does, the map by type is there after 44 to 50 s, and at GitHub once not after 60)
most = 180 if b"__asan_init" in open(hp, "rb").read() else 60
hub, end = "", time.time() + most
while not hub and time.time() < end:
    time.sleep(0.3)
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.1", "", "150"]))
    hub = next((unescape(l.split(T)[1]) for l in ask("index-delta", "0").split(NL) if l.startswith("n\ttype/Hub")), "")
if not hub:
    print(f"no Hub on the map by type within {most} s", end="")
    sys.exit(1)
for page in "2", "300":
    for tab in "values", "bytes":
        back = ask("files", T.join([hub, page, tab])).split(T)
        if len(back) < 4 or "Hub" not in back[2] + back[3]:
            print(f"page {page} of {tab}: {back[2][:200] if len(back) > 2 else back}", end="; ")
p.stdin.close()
p.wait(20)
