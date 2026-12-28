#!/usr/bin/env python3
"""cells.py HEAPPOPOTAMUS PROGRAM [SECONDS] [RTS...]: toys/hs/Cells.hs, which works out the fields of old objects while it
collects many times a second: no value on a page may be another object's. Prints what is wrong, then how many were right."""
import os, random, re, subprocess, sys, tempfile, time

hp, program = sys.argv[1:3]
seconds, rts = float((sys.argv[3:] or ["30"])[0]), sys.argv[4:] or ["-A32m", "-N3"]
home = tempfile.mkdtemp()
serve = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=home, XDG_CACHE_HOME=home, XDG_CONFIG_HOME=home))
unescape = lambda s: re.sub(r"\\(.)", lambda m: {"n": "\n", "t": "\t"}.get(m[1], m[1]), s)


def ask(word, body=""):
    data = body.encode()
    serve.stdin.write(f"{word}\t{len(data)}\n".encode() + data)
    serve.stdin.flush()
    return serve.stdout.read(int(serve.stdout.readline().split(b"\t")[1])).decode(errors="replace")


def of_cells():
    """the box of the Cells, if the map has it by now"""
    ask("refresh", "\n" + "\t".join(["0", "0", "300000", "300000", "9", "", "150"]))
    for line in ask("index-delta", "0").split("\n"):
        f = line.split("\t")
        if f[0] == "n" and unescape(f[1]).endswith("Main.Cell"):
            return f[1]


ask("open", "\t".join([program, "type", "+RTS", *rts, "-RTS"]))
box, right, small, wrong, rng, looks = None, 0, 0, [], random.Random(2), 0
end = time.time() + 20 + seconds
while time.time() < end:
    if not box or looks % 10 == 0:
        first, box = not box, of_cells() or box
        if first and box:
            end = time.time() + seconds
    looks += 1
    if not box:
        time.sleep(0.2)
        continue
    # a page of the table, its cells by the row they are in: "one = (7, "n7")"
    said = ask("files", f"{box}\t{rng.randint(1, 30)}\tvalues").rstrip("\n").split("\t")
    rows = {}
    for line in unescape(said[3]).split("\n") if len(said) > 3 else []:
        f = [unescape(x) for x in line.split("\t")]
        if len(f) > 5 and f[4][:1] == "f":
            rows.setdefault(f[0], []).append(f[5])
    for row in rows.values():
        own = next((m[1] for m in (re.match(r"cell = (\d+)$", x) for x in row) if m), None)
        for value in row if own else []:
            name, _, says = value.partition(" = ")
            says = says.split(", made by")[0]
            if name == "low" and says[:4] == "Just":
                if says == f"Just {int(own) % 10}":
                    small += 1
                elif says != "Just _":
                    wrong.append(f"Cell {own}: {value[:80]}")
                continue
            told = [x or y or z for x, y, z in re.findall(r'"n(\d+)"|Inner (\d+)|\((\d+),', says)]
            if name == "cell" or (not told and not re.search(r"\d{6}", says)):
                continue
            if told and all(x == own or ("..." in says and own.startswith(x)) for x in told):
                right += 1
            else:
                wrong.append(f"Cell {own}: {value[:80]}")
serve.stdin.close()
serve.wait(20)
for w in wrong[:5]:
    print(w)
if wrong:
    print(f"{len(wrong)} of another object's,", end=" ")
print(f"{right} right, {small} small numbers")
sys.exit(bool(wrong) or right < 100 or small < 20)
