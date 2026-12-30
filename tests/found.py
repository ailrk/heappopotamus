#!/usr/bin/env python3
"""found.py HEAPPOPOTAMUS PROGRAM: a word looked for in all of a program's memory, from the window's search to the tab with its places, where
they are known (tests/texts.c, built). Prints what is wrong; exits 1 if anything is."""
import os, re, subprocess, sys, tempfile, time

hp, program = sys.argv[1:3]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
wrong = []
copy = "".join(chr(ord("a") + (k * 7 + 3) % 26) for k in range(60))


def expect(what, true, shown=""):
    if not true:
        wrong.append(f"{what}: {str(shown)[:600]!r}")


def unescape(t):
    return re.sub(r"\\(.)", lambda m: {"t": "\t", "n": "\n"}.get(m[1], m[1]), t)


p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state))
heard = []


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    said = p.stdout.read(int(p.stdout.readline().decode().rstrip(NL).split(T)[1])).decode()
    if word != "find" and word != "files":
        heard.append(said)
    return said


def look():
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "3", "", "150"]))
    return ask("index-delta", "0")


def page(*more):
    back = ask("files", T.join([".", "1", "found", *more])).rstrip(NL).split(T)
    return unescape(back[2]), [[unescape(f) for f in x.split(T)] for x in unescape(back[3]).split(NL) if x]


def whole(word):
    """typed, chosen, and read to the end"""
    rows = [l.split(T) for l in ask("find", f"20{T}{word}").split(NL)[1:]]
    time.sleep(0.8)
    for _ in range(60):
        text, spans = page()
        if "still reading" not in text and f'"{word}"' in text.split(NL)[0]:
            break
        time.sleep(0.1)
        ask("refresh", "")
    return rows, text, spans


def tabs():
    return next((unescape(l.split(T)[3]) for l in look().split(NL) if l.startswith(T.join(["a", ".", "tabs"]))), "")


ask("open", program + T + "site")
time.sleep(1)
look()
expect("no tab before anything was looked for", tabs().startswith("texts\t"), tabs())
part = copy[:36]  # (it goes round after 26: this one is there once in each)
rows, text, spans = whole(part)
expect("the search has a row for it, last, that leads to the program's box and doesn't have the word in its id",
       rows[-1][0] == "." and part in rows[-1][1] and rows[-1][2] == "search" and not any(part in r[0] for r in rows), rows)
expect("the tab is there, before the texts", re.match(r"found\t1\t\S*\tpanel", tabs()) or tabs().startswith("found\t1\t"), tabs())
found = [l for l in text.split(NL) if copy[:20] in l and l.endswith("  text")]
expect("each of the forty copies is told: where, and what stands around", len(found) == 40 and all("copy_new" in l for l in found) and text.split(NL)[0].startswith(f'"{part}"  40 times as text, in capitals or not'), text[:900])
key = next(x[4] for x in spans if len(x) > 4 and x[4] and x[4].startswith("h"))
side, ways = page("panel", key)
expect("beside it all of that text, and the way to its chunk", f"value{NL}" in side and copy in side and "copy_new" in side and any(len(x) > 6 and x[6].startswith("0x") for x in ways), (side, ways))
# between another level and the next look there is no map: nothing is said, and nothing ends
ask("grain", "address")
expect("asked for before the next look: empty", (page("panel", key)[0], page()[0]) == ("", ""), "")
look()
expect("and there again after it", copy in page("panel", key)[0], page("panel", key)[0][:300])
ask("grain", "site")
look()
_, text, _ = whole(part.upper())
expect("a word in capitals is meant so", "0 times as text" in text and "none" in text, text)
_, text, _ = whole("AB")
expect("in UTF-16, too", len(re.findall("text, UTF-16", text)) >= 7 and "ABCDEFGHIJKLMNOPQRST" in text, text[:900])
_, text, _ = whole("\u00e9\u1e01")
expect("a word whose last letter has three bytes, in a text that is cut within such a letter", re.search("^0x.*\u00e9\u1e01\u1e01.*  text$", text, re.M) and "(no text any more" not in text, text[:900])
_, text, _ = whole("424242424")
expect("a number is looked for as one, and is there in four bytes", re.search(r"^0x\S+ +main, 4 B, \+0 +424242424 +number, 4 bytes$", text, re.M) and "as a number" in text, text[:600])
_, text, _ = whole("no such text %s \\ there")
expect("what isn't there", "0 times as text" in text and f"{NL}  none" in text, text)
ask("find", "20" + T + "x")
expect("a single letter is no search", '"x"' not in ask("find", "20" + T + "x"))
expect("the word is in nothing but the answer to the search and the tab", not any(part in s or "424242424" in s for s in heard), "")
p.stdin.write(b"quit\t0\n")
p.stdin.close()
expect("it ends as it should", p.wait(20) == 0)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
