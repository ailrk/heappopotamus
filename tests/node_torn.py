#!/usr/bin/env python3
"""node_torn.py HEAPPOPOTAMUS NODE: values as they are read while the program writes them (toys/node/shop/torn.js): a text that leads
back to itself, and a list with an item that leads out of the heap. Asked for one, heappopotamus answers, and goes on. Prints what is
wrong; exits 1 if anything is."""
import os, re, select, shutil, struct, subprocess, sys, tempfile, time

hp, node = map(os.path.realpath, sys.argv[1:3])
shop = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "toys/node/shop")
T, NL = "\t", "\n"
LONGEST = 30  # seconds for an answer
state = tempfile.mkdtemp()
wrong = []


class Gone(Exception):
    pass


p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, cwd=shop, bufsize=0,
                     env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state))


def ask(word, body=""):
    b, back, until = body.encode(), b"", time.time() + LONGEST
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    while True:
        head, nl, rest = back.partition(b"\n")
        if nl and len(rest) >= int(head.split(b"\t")[1]):
            return rest.decode(errors="replace")
        if not select.select([p.stdout], [], [], max(0, until - time.time()))[0]:
            raise Gone(f"no answer in {LONGEST} seconds")
        more = os.read(p.stdout.fileno(), 1 << 20)
        if not more:
            raise Gone(f"heappopotamus ended ({p.wait(10)})")
        back += more


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T, "r": "\r"}.get(m[1], m[1]), s)


def page(*asked):
    f = ask("files", T.join(asked)).rstrip(NL).split(T)
    return (unescape(f[2]), [l.split(T) for l in unescape(f[3]).split(NL)]) if len(f) > 3 else ("", [])


def look():
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "3", "", "150"]))
    return ask("index-delta", "0")


def value(kind):
    """the first of a type, as the panel shows it"""
    keys = [unescape(f[4]) for f in page(kind, "1", "values")[1] if len(f) > 4 and f[4].startswith("o@")]
    return page(kind, "1", "values", "panel", keys[0])[0] if keys else ""


def spoil(name, what, by):
    """the words that point to the text beginning so are others: by(where the word is)"""
    pid = next((int(d) for d in os.listdir("/proc") if d.isdigit() and parent(d) == p.pid and os.path.realpath(f"/proc/{d}/exe") == node), 0)
    if not pid:
        wrong.append(f"{name}: the program isn't found")
        return
    with open(f"/proc/{pid}/maps") as f:
        parts = [tuple(int(x, 16) for x in l.split()[0].split("-")) for l in f if len(l.split()) == 5 and " rw" in l]
    changed = 0
    with open(f"/proc/{pid}/mem", "r+b", 0) as mem:
        held = []
        for lo, hi in parts:
            try:
                mem.seek(lo)
                held.append((lo, mem.read(hi - lo)))
            except OSError:
                pass
        for lo, b in held:
            for m in re.finditer(re.escape(what), b):
                to = struct.pack("<Q", lo + m.start() - 16 + 1)  # (its letters stand 16 bytes in)
                for at, c in held:
                    k = c.find(to)
                    while k >= 0:
                        if not k % 8:
                            mem.seek(at + k)
                            mem.write(struct.pack("<Q", by(at + k)))
                            changed += 1
                        k = c.find(to, k + 1)
    if not changed:
        wrong.append(f"{name}: nothing was found to spoil: this shows nothing")


def parent(pid):
    try:
        with open(f"/proc/{pid}/stat") as f:
            return int(f.read().rsplit(")", 1)[1].split()[1])
    except (OSError, IndexError):
        return 0


try:
    ask("open", T.join([node, "type", "--expose-gc", "torn.js"]))
    for _ in range(100):
        time.sleep(0.2)
        if "type/torn.js:Holder" in look():
            break
    whole, items = value("type/torn.js:Holder"), value("type/torn.js:List")
    if "needle-left" not in whole or "needle-first" not in items:
        wrong.append(f"as it is made: {whole[:300]!r} {items[:300]!r}")
    # (a text of two has its first 16 bytes in, a part what it is of: each leads to itself then)
    spoil("a text of two", b"needle-left", lambda at: at - 16 + 1)
    spoil("a part of a text", b"needle-the-whole", lambda at: at - 16 + 1)
    spoil("a list", b"needle-first", lambda at: 0x7123_4567_8001)
    for kind in "Holder", "List":
        try:
            look()
            said = value(f"type/torn.js:{kind}")
        except Gone as e:
            wrong.append(f"{kind}, spoilt: {e}")
            break
        if kind == "List" and "needle-second" not in said:
            wrong.append(f"a list with an item that leads nowhere: the other is there: {said[:300]!r}")
finally:
    p.kill()
    p.wait()
    shutil.rmtree(state, True)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
