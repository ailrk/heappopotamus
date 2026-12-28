#!/usr/bin/env python3
"""tight.py HEAPPOPOTAMUS BANK SHAPE: how tight things lie, as the map says it, of toys/bank.c and toys/shape.c. By type is
counted by another way than by call site, and each of the bank's types has one call site: they must say the same, and what
the chunks' addresses say. In a shape each link says how far it leads. Prints what is wrong; exits 1 if anything is."""
import os, re, subprocess, sys, tempfile, time

hp, bank, toy = sys.argv[1:4]
T, NL, PAGE = "\t", "\n", os.sysconf("SC_PAGESIZE")
try:
    LINE = int(open("/sys/devices/system/cpu/cpu0/cache/index0/coherency_line_size").read())
except OSError:
    LINE = 64
wrong = []


def index(program, grain, scale="0.05"):
    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=tempfile.mkdtemp()))

    def ask(word, body=""):
        p.stdin.write(f"{word}{T}{len(body)}{NL}{body}".encode())
        p.stdin.flush()
        return p.stdout.read(int(p.stdout.readline().decode().split(T)[1])).decode()

    ask("open", program + T + grain)
    time.sleep(1)
    for _ in range(3):
        ask("refresh", NL + T.join(["0", "0", "30000", "30000", scale, "", "150"]))
    said = [line.split(T) for line in ask("index-delta", "0").split(NL)]
    p.stdin.close()
    p.wait(10)
    return said


def of(said, layer="spread"):
    return ({f[1]: int(f[3]) for f in said if f[0] == "a" and f[2] == layer}, {f[1]: f[3] for f in said if f[0] == "l"},
            {f[1]: f[7] for f in said if f[0] == "n"})


def sentence(text):
    return (re.findall(r"On .* as many[^.]*\.", text) or [""])[0]


# by type and by call site (a payment is made each second, so not those)
types, sites = index(bank, "type"), index(bank, "site", "3")
by_type, type_says, _ = of(types)
by_site, site_says, _ = of(sites)
for name, size in ("Account", 32), ("Customer", 48), ("Branch", 32):
    ids = [i for i in by_type if i.startswith(f"type/{name}/")]
    site = f"site-{name.lower()}_new"
    if len(ids) != 1 or by_type[ids[0]] != by_site.get(site):
        wrong.append(f"{name}: by type {[by_type[i] for i in ids]}, by call site {by_site.get(site)}")
        continue
    says = sentence(type_says[ids[0]])
    if not says or says != site_says.get(site):
        wrong.append(f"{name}: by type '{says}', by call site '{site_says.get(site)}'")
    at = [int(f[1], 16) for f in sites if f[0] == "n" and f[3] == "chunk" and f[2].startswith(site + "/")]
    lines = len({x for a in at for x in range(a // LINE, (a + size - 1) // LINE + 1)})
    least = -(-len(at) * size // LINE)
    if at and not says.startswith(f"On {lines} cache lines, {least} would do side by side: "):
        wrong.append(f"{name}: '{says}', and its {len(at)} chunks are on {lines} lines, {least} would do")
    if name == "Account" and len(at) != 32:
        wrong.append(f"Account: {len(at)} of its 32 chunks are shown, so they were not counted here")
for said, grain in (types, "type"), (sites, "site"):
    about = [f[3] for f in said if f[:3] == ["a", ".", "layer-about:spread"]]
    if len(about) != 1 or ["a", ".", "layer:spread", "tint"] not in said:
        wrong.append(f"by {grain}: the layer is not said once: {about}")
if any("as many" in type_says.get(i, "") for i in type_says if i not in by_type):
    wrong.append("by type: a box without the layer's value has its sentence")

# a shape: each link by how far it leads, and what its boxes say in words
said = index(toy, "shape", "3")
links = [f for f in said if f[0] == "e" and f[1] != "use"]  # (a chunk near enough to read says its pointers besides)
if {f[1] for f in links} != {"to the same page", "to another page"}:
    wrong.append(f"a shape: its links are {sorted({f[1] for f in links})}")
near = [f for f in links if f[2].startswith("0x") and f[3].startswith("0x")]
for f in near:  # (a pointer is somewhere in its chunk: those near a page's end could be either, as far as the ids tell)
    a, b = int(f[2], 16), int(f[3], 16)
    if a // PAGE == (a + 256) // PAGE and (a // PAGE == b // PAGE) != (f[1] == "to the same page"):
        wrong.append(f"a shape: from {f[2]} to {f[3]} is said to be {f[1]}")
far, says, names = of(said)
told = {i: s for i, s in says.items() if " step" in s}
if not told:
    wrong.append("a shape: no box says its steps")
for i, s in told.items():
    m = re.fullmatch(r"([\d,]+) steps?, (?:none|([\d,]+) of them) to another page\.", s)
    n, k = (int((x or "0").replace(",", "")) for x in m.groups()) if m else (0, 0)
    if not m or k > n or max(k * 100 // n, 1) != far.get(i):
        wrong.append(f"a shape: {i} says '{s}', and its colour {far.get(i)}")
print(NL.join(wrong[:12]))
sys.exit(1 if wrong else 0)
