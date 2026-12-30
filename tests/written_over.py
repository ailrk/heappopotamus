#!/usr/bin/env python3
"""written_over.py HEAPPOPOTAMUS PROGRAM: texts are found, and then the program writes over them (tests/written_over.c, built): the tab and what
stands beside it say so, and all that is sent stays UTF-8. Prints what is wrong; exits 1 if anything is."""
import os, re, subprocess, sys, tempfile, time

hp, program = sys.argv[1:3]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
now = [os.path.join(state, name) for name in ("text", "wide")]
wrong = []


def expect(what, true, shown=""):
    if not true:
        wrong.append(f"{what}: {str(shown)[:600]!r}")


def unescape(t):
    return re.sub(r"\\(.)", lambda m: {"t": "\t", "n": "\n"}.get(m[1], m[1]), t)


p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    said = p.stdout.read(int(p.stdout.readline().split(b"\t")[1]))
    try:
        return said.decode()
    except UnicodeDecodeError as e:
        expect(f"the answer to {word} is UTF-8", False, said[max(0, e.start - 40):e.start + 40])
        return said.decode(errors="replace")


def page(*more):
    back = ask("files", T.join([".", "1", "found", *more])).rstrip(NL).split(T)
    return unescape(back[2]), [[unescape(f) for f in x.split(T)] for x in unescape(back[3]).split(NL) if x]


def whole(word):
    ask("find", f"20{T}{word}")
    time.sleep(0.8)  # (it is looked for once nobody types any more)
    for _ in range(100):
        text, spans = page()
        if "still reading" not in text and f'"{word}"' in text.split(NL)[0]:
            break
        time.sleep(0.1)
        ask("refresh", "")
    return text, spans


def beside(spans):
    return page("panel", next((x[4] for x in spans if len(x) > 4 and x[4].startswith("h")), ""))[0]


ask("open", T.join([program, "site", *now]))
time.sleep(1)
ask("refresh", NL + T.join(["0", "0", "30000", "30000", "3", "", "150"]))
ask("index-delta", "0")
over = "(no text any more: it was written over)"
for word, file in zip(("Sentence-to", "Wide-text"), now):
    text, spans = whole(word)
    expect(f"{word} is found, and read again", re.search(r"^0x\S+ .*" + word + "-", text, re.M) and over not in text, text)
    open(file, "w").close()
    time.sleep(0.5)
    text, _ = page()
    expect(f"{word} was written over: it says so", over in text, text)
    side = beside(spans)
    expect("and beside it", over in side, side)
p.stdin.write(b"quit\t0\n")
p.stdin.close()
expect("it ends as it should", p.wait(20) == 0)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
