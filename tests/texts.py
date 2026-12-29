#!/usr/bin/env python3
"""texts.py HEAPPOPOTAMUS PROGRAM: the tab of all texts in a program's memory, where they are known (tests/texts.c, built).
Prints what is wrong; exits 1 if anything is."""
import os, re, shutil, subprocess, sys, tempfile, time

hp, program = sys.argv[1:3]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
wrong = []
copy = "".join(chr(ord("a") + (k * 7 + 3) % 26) for k in range(60))
wide = "".join(chr(ord("A") + k) for k in range(20))
long = "".join(chr(ord("!") + (k * 31 + k // 90) % 90) for k in range(2999))


def expect(what, true, shown=""):
    if not true:
        wrong.append(f"{what}: {str(shown)[:600]!r}")


def unescape(t):
    return re.sub(r"\\(.)", lambda m: {"t": "\t", "n": "\n"}.get(m[1], m[1]), t)


p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().decode().rstrip(NL).split(T)[1])).decode()


def files(*asked):
    back = ask("files", T.join(asked)).rstrip(NL).split(T)
    return unescape(back[2]), [[unescape(f) for f in x.split(T)] for x in unescape(back[3]).split(NL) if x]


def look():
    said = ask("refresh", NL + T.join(["0", "0", "30000", "30000", "3", "", "150"]))
    return said, [[unescape(f) for f in l.split(T)] for l in ask("index-delta", "0").split(NL)]


def whole():
    """the page, once all of the memory was read"""
    for _ in range(40):
        text, spans = files(".", "1", "texts")
        if "still reading" not in text:
            return text, spans
        time.sleep(0.1)
        ask("refresh", "")
    return text, spans


ask("open", program + T + "site")
time.sleep(1)
look()
_, index = look()
tabs = next((f[3] for f in index if f[:3] == ["a", ".", "tabs"]), "")
expect("the program's box has the tab", tabs.startswith("texts\t"), tabs)
text, spans = whole()
rows = text.split(NL)[4:]
expect("a row for each: how often, what the copies take, how big each is", any(re.match(rf'40 +2\.3 KB +60 B +copy_new +"{copy}"$', r) for r in rows), text[:900])
expect("in UTF-16, too: two bytes a letter", any(re.match(rf'7 +240 B +40 B +wide_new +"{wide}"$', r) for r in rows), [r for r in rows if "ABCD" in r])
at = {r.split('"')[1]: i for i, r in enumerate(rows) if r.count('"') > 1}
expect("those first whose copies take more", at.get(copy, 99) < at.get(wide, 0), at)
expect("no link in it, and each row one cell", not [x for x in spans if len(x) > 6 and x[6]] and all(x[4] for x in spans if int(x[0]) > 4 and len(x) > 4), spans[:9])
key = next(x[4] for x in spans if len(x) > 4 and int(x[0]) == 5 + at[copy])
for _ in range(40):
    text, spans = files(".", "1", "texts", "panel", key)
    if "still reading" not in text:
        break
    ask("refresh", "")
expect("beside it: how often, and all of it", text.startswith("40 times  60 letters in 60 B" + NL) and f"value{NL}{copy}{NL}" in text, text[:300])
places = text.split("places" + NL)[-1].split(NL)
expect("its places, each with what it is in", len([l for l in places if re.match(r" +0x[0-9a-f]+  copy_new, 64 B, \+0$", l)]) == 40, places[:4])
expect("each a way there", len([x for x in spans if len(x) > 6 and x[6]]) == 40, spans[-3:])
first, _ = files(".", "1", "texts", "panel", "")
expect("beside no row: the page's first", first and "value" + NL in first, first[:200])
expect("no such text, no such page", files(".", "1", "texts", "panel", "t1234.1")[0] == "" and files(".", "9999", "texts")[0] == "" and files("site-copy_new", "1", "texts")[0] == "", "")
# between another level and the next look there is no map: nothing is said, and nothing ends
ask("grain", "address")
expect("asked for before the next look: empty", (files(".", "1", "texts", "panel", key)[0], files(".", "1", "texts")[0]) == ("", ""), "")
look()
expect("and there again after it", files(".", "1", "texts", "panel", key)[0].startswith("40 times"), "")
ask("grain", "site")
look()
# one that is longer than a row
found, narrow, filler = "", [], []
_, index = look()
pages = int(next(f[3] for f in index if f[:3] == ["a", ".", "tabs"]).split(T)[1])
for k in range(1, pages + 1):
    text, spans = files(".", str(k), "texts")
    narrow += [r for r in text.split(NL) if r.count("\u00e9") > 20 and r.endswith(" 223")]
    filler += [r for r in text.split(NL) if "\u201f" in r]
    for i, r in enumerate(text.split(NL)):
        if long[:40].split('"')[0] in r and "2,999" in r:
            found = files(".", str(k), "texts", "panel", next(x[4] for x in spans if len(x) > 4 and int(x[0]) == i + 1))[0]
expect("a long one is cut in its row, with its length, and whole beside it", long in found, (pages, found[:200]))
expect("arm64's filler (nop) is no text", not filler, filler[:3])
expect("a row ends behind a whole letter", len(narrow) == 1 and narrow[0].endswith('"' + "\u00e9" * 23 + "\u1e01" * 68 + '..." 223'), narrow)
# after its end what was read stays, though it would be time to read anew
pid = int(re.search(r"\(pid (\d+)\)", next(f[7] for f in index if f[:2] == ["n", "."]))[1])
os.kill(pid, 9)
for _ in range(8):
    time.sleep(1)
    look()
    text, _ = files(".", "1", "texts")
expect("the program has ended: its texts stay, by their beginning", f'"{copy[:30]}' in text, text[:300])
text, _ = files(".", "1", "texts", "panel", key)
expect("and beside one that it isn't there any more", copy[:30] in text and "isn't there any more" in text, text[:300])
p.stdin.write(b"quit\t0\n")
p.stdin.close()
p.wait(10)
shutil.rmtree(state)
print("; ".join(wrong)[:4000], end="")
sys.exit(1 if wrong else 0)
