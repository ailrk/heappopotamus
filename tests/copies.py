#!/usr/bin/env python3
"""copies.py HEAPPOPOTAMUS PROGRAM: chunks with the very same content, as the map by call site tells them, of toys/copies.c, whose
contents are known; and again after it has freed some and written others. Prints what is wrong; exits 1 if anything is."""
import os, re, signal, subprocess, sys, tempfile, time

hp, program = sys.argv[1:3]
T, NL = "\t", "\n"
wrong = []
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=tempfile.mkdtemp()))


def ask(word, body=""):
    p.stdin.write(f"{word}{T}{len(body)}{NL}{body}".encode())
    p.stdin.flush()
    return p.stdout.read(int(p.stdout.readline().decode().split(T)[1])).decode()


def look():
    ask("refresh", "all" + NL + T.join(["0", "0", "30000", "30000", "0.05", "", "150"]))
    return [line.split(T) for line in ask("index-delta", "0").split(NL)]


def told(index):
    """by function: its layer's value and its card, without how long ago it was counted, and how tight its chunks lie"""
    value = {f[1]: int(f[3]) for f in index if f[0] == "a" and f[2] == "copies"}
    card = {f[1]: re.sub(r"^On [\d,]+ cache lines, .* times as many\. ?|, \d+ s ago", "", f[3]) for f in index if f[0] == "l"}
    return {i[5:]: (value.get(i, 0), card.get(i, "")) for i in (f[1] for f in index if f[0] == "n") if re.fullmatch(r"site-\w+", i)}


def expect(when, want):
    """soon: what is counted is counted again when some time has passed"""
    for _ in range(60):
        now = told(look())
        bad = [f"{of}: {now.get(of)}, not {is_}" for of, is_ in want.items() if now.get(of) != is_]
        if not bad:
            return
        time.sleep(0.2)
    wrong.append(f"{when}: " + "; ".join(bad))


ask("open", program + T + "site")
rest = {
    "line_new": (0, ""),
    "empty_new": (0, "All of its 50 chunks are zeros: 48 KB."),
    "big_new": (50, "2 of its 4 chunks are copies of another: 3072 KB of 6144 KB, 50 %."),
    "left_new": (0, ""),
    "right_new": (100, "A copy of another chunk."),
}
expect("at first", {**rest, "name_new": (99, "298 of its 300 chunks are copies of another: 9536 B of 9600 B, 99 %.")})
index = look()
pid = int(next(re.search(r"\(pid (\d+)\)", f[7])[1] for f in index if f[0] == "n" and f[1] == "."))
if [f[3] for f in index if f[0] == "a" and f[2] == "layer-ran:copies"] != ["3"]:
    wrong.append("the layer is not told as one of three call sites")
cards = [f[1] for f in index if f[0] == "l"]
if len(cards) != len(set(cards)):
    wrong.append(f"a box has two cards, and which is shown is chance: {sorted({i for i in cards if cards.count(i) > 1})}")
# a program that stands still: nothing new to send, however often it is asked
have = ask("index-delta", "0").split(NL)[0].split()[-1]
for _ in range(5):
    time.sleep(0.3)
    ask("refresh", NL)
    delta = ask("index-delta", have)
    have = delta.split(NL)[0].split()[-1]
    if "copies" in delta:
        wrong.append(f"nothing changed, and it is sent again: {delta[:300]!r}")
        break
os.kill(pid, signal.SIGUSR1)
expect("half of the names freed", {**rest, "name_new": (99, "148 of its 150 chunks are copies of another: 4736 B of 4800 B, 99 %.")})
os.kill(pid, signal.SIGUSR1)
expect("each name another", {**rest, "name_new": (0, "")})
p.stdin.close()
p.wait(10)
print("; ".join(wrong))
sys.exit(1 if wrong else 0)
