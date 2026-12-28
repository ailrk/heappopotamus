#!/usr/bin/env python3
"""whose.py HEAPPOPOTAMUS PROGRAM [CPP]: whose each text and each place is, where it is known (tests/whose.c, built; tests/whose.cpp, too, if
it is given). Prints what is wrong; exits 1 if anything is."""
import os, re, subprocess, sys, tempfile, time

hp, program = sys.argv[1:3]
cpp = sys.argv[3] if len(sys.argv) > 3 else ""
T, NL = "\t", "\n"
wrong = []
text = "".join(chr(ord("A") + (k * 11 + 5) % 26) for k in range(24))
OWN = {"parse_row": 293, "keep_name": 20, os.path.basename(program) + "'s data": 3, "the main thread's stack": 1, "a thread's stack": 1, "mapped by main": 1, "not known": 2, "freed": 3}


def expect(what, true, shown=""):
    if not true:
        wrong.append(f"{what}: {str(shown)[:700]!r}")


def unescape(t):
    return re.sub(r"\\(.)", lambda m: {"t": "\t", "n": "\n"}.get(m[1], m[1]), t)


state = tempfile.TemporaryDirectory()
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=dict(os.environ, XDG_STATE_HOME=state.name, XDG_CONFIG_HOME=state.name))


def ask(word, body=""):
    b = body.encode()
    p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().decode().rstrip(NL).split(T)[1])).decode()


def page(*what):
    """once all is read"""
    for _ in range(100):
        back = ask("files", T.join([".", *what])).rstrip(NL).split(T)
        if "still reading" not in back[2]:
            break
        ask("refresh", "")
        time.sleep(0.02)
    return unescape(back[2]), [[unescape(f) for f in x.split(T)] for x in unescape(back[3]).split(NL) if x]


def counted(line):
    return {m[1]: int(m[2].replace(",", "")) for m in re.finditer(r"(\S.*?) ([\d,]+)(?:   |$)", line)}


ask("open", program + T + "site")
time.sleep(1)
for _ in range(2):
    ask("refresh", NL + T.join(["0", "0", "3000", "3000", ".1", "", "150"]))
    ask("index-delta", "0")
told, spans = page("1", "texts")
rows = told.split(NL)
row = next((i for i, r in enumerate(rows) if f'"{text}"' in r), -1)
expect("a text of many: its first owner, and that there are others", row >= 0 and re.match(r"324 +7\.\d KB +24 B +\S.*, others +\"", rows[row]), rows[row] if row >= 0 else told[:500])
if row >= 0:
    side, _ = page("1", "texts", "panel", next(x[4] for x in spans if len(x) > 4 and int(x[0]) == row + 1))
    line = side.split(f"{NL}from{NL}")[-1].split(NL)[0].strip()
    expect("beside it: how many are whose, all of them, what is freed at the end", counted(line) == OWN and line.startswith("parse_row 293 ") and line.endswith("not known 2   freed 3"), line)
ask("find", "20" + T + text)
time.sleep(0.8)
page("1", "found")
one, _ = page("1", "found")
expect("what was looked for: the same", counted(one.split(NL)[2].removeprefix("in  ")) == OWN, one.split(NL)[:4])
all_rows = []
for k in range(1, 5):
    told, _ = page(str(k), "found")
    here = [r for r in told.split(NL) if r.startswith("0x")]
    all_rows += here
    ask("refresh", "")
    ask("index-delta", "0")
at = [int(r.split()[0], 16) for r in all_rows]
expect("each place once", len(at) == 324 == len(set(at)), len(at))
tail = [r.split("  ")[-1].strip() for r in all_rows[-5:]]
expect("what is somebody's first, what is freed last, each by address", tail == ["not known"] * 2 + ["freed"] * 3 and at[:319] == sorted(at[:319]) and at[319:321] == sorted(at[319:321]) and at[321:] == sorted(at[321:]), tail)
where = [r[17 + 50 + 17 - 1:] for r in all_rows]
expect("each says what it is in", sum(w == "parse_row, 160 B, +64" for w in where) == 293 and sum(w.startswith("variable, in ") for w in where) == 3 and sum(w == "keep_name, 48 B, +0" for w in where) == 20, where[-12:])


def looked_for(word):
    ask("find", "20" + T + word)
    time.sleep(0.8)
    page("1", "found")
    return page("1", "found")[0]


# what lives is never called freed, though malloc's headers would do for it: only glibc's own mark, or both ends of a free one, say so
for word in ("nobody-saw ", "right-behind "):
    told = looked_for(word)
    ends = [r.split("  ")[-1].strip() for r in told.split(NL) if re.match(rf"0x\S+  {word}\d", r)]
    expect(f"{word.strip()}: living, and nobody knows whose", ends.count("not known") == 20 and "freed" not in ends, told[:600])

# who holds something, by its address; and bytes, which may be meant as text
marked = looked_for("".join(chr(ord("a") + (k * 7 + 1) % 26) for k in range(20)))
where = re.search(r"^(0x\S+)  .* held_new, 80 B, \+0$", marked, re.M)
expect("the one that is held", where, marked)
if where:
    for typed in (where[1], where[1][2:]):
        told = looked_for(typed)
        whose = counted(told.split(NL)[2].removeprefix("in  "))
        expect("who holds an address: five chunks and a variable, and not the one that has its middle", told.startswith(f'"{typed}"  held at ') and whose.get("hold_new") == 5
               and len(re.findall(rf"^0x\S+  {where[1]} .* hold_new, 32 B, \+8$", told, re.M)) == 5 and f"holder, in {os.path.basename(program)}'s data" in told, told)
told = looked_for("46 51 42 4d 58 49 54 45")
expect("bytes are told as bytes, and as text", told.split(NL)[0].endswith("  0 times as text, in capitals or not, 324 times as bytes") and "46 51 42 4d 58 49 54 45  50 41 4c 57 48 53 44 4f" in told, told[:600])

# beside a text, asked for between another level and the next look: nothing, and nothing ends
beside = next((x[4] for x in page("1", "texts")[1] if len(x) > 4 and x[4]), "")
ask("grain", "address")
expect("beside a text, before the next look: empty", beside and page("1", "texts", "panel", beside)[0] == "", beside)

# by type: the field it is in, and who holds what it is in
ask("open", program + T + "type")
time.sleep(1.5)
for _ in range(3):
    ask("refresh", NL + T.join(["0", "0", "3000", "3000", ".1", "", "150"]))
    ask("index-delta", "0")
told = looked_for("whoever-")
expect("by type a place is told by the thing and its field", len(re.findall(r"^0x\S+  whoever-\d+ .* Order\.who, 48 B, \+8$", told, re.M)) == 30, told[:900])
noted = looked_for("noted-down")
expect("one in a row of letters is told by the row", len(re.findall(r" u?char\[\], 40 B, \+0$", noted, re.M)) == 30, noted[:600])
_, spans = page("1", "found")
key = next((x[4] for x in spans if len(x) > 4 and x[4] and noted.split(NL)[int(x[0]) - 1].endswith("40 B, +0")), "")
side = page("1", "found", "panel", key)[0]
expect("beside it who holds it, by which field", re.search(r"held by\n.*\nOrder +note +\{", side), (key, side, noted[:400]))

# in C++, too, by the field as it was written: not by what a std::string is made of, nor lost behind a template's arguments; in a union by what is
# around it, as which member is meant isn't known
if cpp:
    ask("open", cpp + T + "type")
    time.sleep(1.5)
    for _ in range(3):
        ask("refresh", NL + T.join(["0", "0", "3000", "3000", ".1", "", "150"]))
        ask("index-delta", "0")
    told = looked_for("quartz-")
    heap = dict(re.findall(r"^0x\S+ +quartz-(\w+) .*  (\S.*), [\d.]+ K?B, \+\d+$", told, re.M))
    expect("in C++ a place is told by the field as it was written", heap == {"name": "Dog.name", "chip": "Dog.chip", "code": "Dog.code", "either": "Dog", "words": "Dog.said", "value": "Box<std::string, std::string>.value", "more": "Box<std::string, std::string>.more"}, (heap, told[:1500]))
p.stdin.write(b"quit\t0\n")
p.stdin.close()
expect("it ends as it should", p.wait(20) == 0)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
