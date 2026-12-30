#!/usr/bin/env python3
"""found_type.py HEAPPOPOTAMUS python|haskell|WORD=ROW PROGRAM...: what is looked for in the memory of a program whose runtime knows whose an
address is (Runtime.objects_at) is told by the object it is in, and by its field: by type, on the tab and beside it. PROGRAM:
toys/objects.py, toys/hs/Types.hs; of another language what to look for, and a pattern for a row there must be then. Prints what is wrong; exits 1 if anything is."""
import os, re, subprocess, sys, tempfile, time

hp, language, program = sys.argv[1], sys.argv[2], sys.argv[3:]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
wrong = []


def expect(what, true, shown=""):
    if not true:
        wrong.append(f"{what}: {str(shown)[:900]!r}")


def unescape(t):
    return re.sub(r"\\(.)", lambda m: {"t": "\t", "n": "\n"}.get(m[1], m[1]), t)


# (toys/node/shop/shop.js makes this file when it has started and V8 has collected: a text that is moved between the search and the
# reading isn't where it was found)
ready = os.path.join(state, "ready")
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state, SHOP_READY=ready, PYTHONDONTWRITEBYTECODE="1"))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().decode().rstrip(NL).split(T)[1])).decode()


def look():
    ask("refresh", NL + T.join(["0", "0", "30000", "30000", "3", "", "150"]))
    return ask("index-delta", "0")


def page(*more):
    back = ask("files", T.join([".", "1", "found", *more])).rstrip(NL).split(T)
    return unescape(back[2]), [[unescape(f) for f in x.split(T)] for x in unescape(back[3]).split(NL) if x]


def whole(word):
    ask("find", f"20{T}{word}")
    time.sleep(0.8)  # (it is looked for once nobody types any more)
    text = spans = ""
    for _ in range(100):
        time.sleep(0.1)
        ask("refresh", "")
        text, spans = page()
        if text and "still reading" not in text and f'"{word}"' in text.split(NL)[0]:
            break
    if "-v" in os.environ.get("FOUND_TYPE", ""):
        print(text[:3000])
    return text, spans


def beside(spans, row):
    """what stands beside the row with this in it"""
    return next((page("panel", x[4])[0] for x in spans if len(x) > 4 and x[4].startswith(f"h{row[2:]}.")), "")


ask("open", T.join([program[0], "", *program[1:]]) if len(program) > 1 else program[0] + T + "type")
ask("grain", "type")
until = time.time() + 60
want = {"python": "Slotted", "haskell": "Account"}.get(language, "type/")
while time.time() < until and want not in look():
    time.sleep(0.5)
while time.time() < until and program[-1].endswith("shop.js") and not os.path.exists(ready):
    time.sleep(0.1)
time.sleep(1)
look()
if language == "python":
    text, spans = whole("only one says this")
    row = re.search(r"^(0x\S+) +str, \d+ B, \+\d+ .*only one says this", text, re.M)
    expect("a text is in a str, and how far", row, text)
    side = beside(spans, row[1]) if row else ""
    expect("beside it who holds it", re.search(r"held by(.|\n)*Slotted", side), side)
    text, _ = whole("1234.5678")
    expect("a number is in a float", re.search(r"^0x\S+ +float, \d+ B, \+16 ", text, re.M), text)
elif language != "haskell":
    word, row = language.split("=", 1)
    text, _ = whole(word)
    expect(f"{word} is told by its object", re.search(r"^0x\S+ +" + row, text, re.M), text)
else:
    text, spans = whole("GET / HTTP/1.1")
    row = re.search(r"^(0x\S+) +ByteArray#?, [\d.]+ [KMG]?B, \+\d+ ", text, re.M)
    expect("a ByteString's bytes are in its array", row, text)
    side = beside(spans, row[1]) if row else ""
    expect("beside it who holds that", re.search(r"held by(.|\n)*PlainPtr", side), side)
    text, spans = whole("2999")
    expect("a number is in its record's field", re.search(r"^0x\S+ +Account\.number, 32 B, \+\d+ +2999 ", text, re.M), text)
p.stdin.write(b"quit\t0\n")
p.stdin.close()
expect("it ends as it should", p.wait(20) == 0)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
