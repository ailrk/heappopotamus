#!/usr/bin/env python3
"""same.py OLD NEW PROGRAM [ARG...]: two builds of heappopotamus asked the same things of the same
program say the same, byte for byte (the pid, the nodes' hashes and when
chunks were born aside, and the hashes made of that). For a change that should change nothing: code moved,
not behaviour. The program is started without ASLR and must come to rest (toys/still.c), or two runs of
ONE build differ: each is run twice, and what differs between those is left out (past one line in
ten, no verdict is given: a toy that never rests).

The talk: by address and by site; far out, then close on a bucket (its chunks shown, their texts asked
for), closer, a pause with the view moved in it, the pause ended, far out again. After each step the
whole index. And what the editor reads: of boxes of each kind their tabs' pages, and beside each page the panel
of its cells, in a pause, too. Of a program whose runtime says its heap by type, that map as well: each
type's page, its values, their panels, and the objects these lead to.
Prints the first lines that differ; exits 1 if any do."""
import re, subprocess, sys, time

import atexit, os, shutil, tempfile

program = sys.argv[3:]
# each build copied, with what is beside it (the tap, the runtimes), and run from one and the same path: the tap's is in
# the program's environment, and so in its memory
aside = tempfile.mkdtemp()
atexit.register(shutil.rmtree, aside, True)
builds = []
for name, hp in (("old", sys.argv[1]), ("new", sys.argv[2])):
    shutil.copytree(os.path.dirname(os.path.realpath(hp)), os.path.join(aside, name), symlinks=True,
                    ignore=shutil.ignore_patterns("toy*", "hs", "ml", "erlang", "*.o"))
    builds.append(os.path.join(aside, name))
old, new = builds
now_at = os.path.join(aside, "now")
os.environ["XDG_STATE_HOME"] = aside  # the programs' logs: with the rest, not among the user's own
T, NL = "\t", "\n"

def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)

def escape(s):
    return s.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")

def settled(said):
    """what was said, line by line (a page's too, so that one byte that is another every run hides no more than its
    line), without what no two runs have alike: the pid, when a chunk was born, by itself and in the id of a change"""
    text = NL.join(said).replace("\\n", NL)
    text = re.sub(r"\(pid \d+", "(pid N", text)
    text = re.sub(r"born \d+\.\d+s", "born Ts", text)
    text = re.sub(r"@[0-9a-f]{12,16}(?=\.\d)", "@H", text)  # an object's place on a page, by its chunk's birth
    text = re.sub(r"(?m)^(l\t[^\t]*\t)[0-9a-f]{32}", r"\1H", text)  # and a text's own hash
    return re.sub(r"(@[0-9a-f]+:)[0-9a-f]+~", r"\1T~", text).split(NL)

def talk(hp, grain):
    os.rename(hp, now_at)
    try:
        return talk_with(os.path.join(now_at, os.path.basename(sys.argv[1])), grain)
    finally:
        os.rename(now_at, hp)

def talk_with(hp, grain):
    p = subprocess.Popen(["setarch", "-R", hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.DEVNULL)

    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        head = p.stdout.readline().decode().rstrip(NL)
        return head.split(T)[0] + NL + p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

    said = []

    def whole(step):
        ix = ask("index-delta", "0")
        said.append(f"==== {grain or 'address'}: {step}")
        # the answer's word and the version line aside; a node's hash too, which has when its chunks
        # were born in it and so is another every run
        recs = [l.split(T) for l in ix.split(NL)[2:] if l]
        said.extend(sorted(T.join(f[:4] + ["-"] + f[5:] if f[0] == "n" else f) for f in recs))
        return ix.split(NL)

    def view(x0, y0, x1, y1, scale, flags=""):
        body = flags + NL + T.join(str(v) for v in (x0, y0, x1, y1, scale, "", 150))
        changed = ask("refresh", body).split(NL)[1].split(T)[0]
        said.append(f"==== {grain or 'address'}: refresh [{flags}] says CHANGED {changed}")

    def cells(record):
        """the keys of a page's cells, each once, in their order: a t record's SPANS, unescaped twice"""
        f = record.split(NL, 1)[-1].split(T)
        keys = []
        for line in unescape(f[3] if len(f) > 3 else "").split(NL):
            of = line.split(T)
            if len(of) > 4 and of[4]:
                keys.append(unescape(of[4]))
        return list(dict.fromkeys(keys))

    def links(record):
        f = record.split(NL, 1)[-1].split(T)
        spans = [line.split(T) for line in unescape(f[3] if len(f) > 3 else "").split(NL)]
        return list(dict.fromkeys(unescape(of[6]) for of in spans if len(of) > 6 and of[6]))

    def some(items, most):
        """the first ones, the last, and some from between, evenly"""
        if len(items) <= most:
            return items
        return [items[i * (len(items) - 1) // (most - 1)] for i in range(most)]

    def read(node, tabs, most, flags=""):
        """a node's tabs: the first page and the last, and beside each the panel of some of its cells"""
        led = []
        for line in tabs:
            name, pages = (line.split(T) + ["1"])[:2]
            for k in sorted({1, int(pages or 1)}):
                asked = T.join([escape(node), str(k), escape(name)])
                page = ask("files", asked)
                said.append(f"==== {grain or 'address'}: {node}, {name} {k} {flags}")
                said.append(page)
                led += links(page)
                for key in [""] + some(cells(page), most):
                    panel = ask("files", asked + T + T.join(["panel", escape(key)]))
                    said.append(f"==== {grain or 'address'}: {node}, {name} {k}, beside {key!r} {flags}")
                    said.append(panel)
                    led += links(panel)
        return list(dict.fromkeys(led))

    def tabbed(ix):
        """the nodes with tabs in an index, and their lines"""
        rows = [l.split(T) for l in ix if l.startswith("a" + T)]
        return {unescape(f[1]): [l for l in unescape(f[3]).split(NL) if l] for f in rows if f[2] == "tabs"}

    ask("hello", "3")
    opened = ask("open", T.join([program[0], grain] + program[1:]))
    said.append(opened)
    if grain == "type" and "type" not in opened.split(T)[3].split(" "):
        p.stdin.close()
        p.wait(20)
        return []
    time.sleep(1.5)  # it comes to rest
    far = (0, 0, 60000, 60000, 0.02)
    view(*far)
    ix = whole("far")
    if grain == "type":
        for wait in range(40):  # a big heap is counted in parts, from look to look
            if any(i.startswith("type/") for i in tabbed(ix)):
                break
            time.sleep(0.5)
            view(*far)
            ix = whole("far, asked again")
            del said[1:]
        ix = whole("far, answered")
        view(0, 0, 60000, 60000, 2.0)  # what is closed is gone into
        ix, same = whole("near"), 0
        for _ in range(60):  # until three looks in a row say the same
            time.sleep(0.3)
            del said[1:]
            view(0, 0, 60000, 60000, 2.0)
            was, ix = settled(ix[2:]), whole("near")
            same = same + 1 if was == settled(ix[2:]) else 0
            if same == 3:
                break
        of = tabbed(ix)
        led = []
        for node in some(sorted(i for i in of if i.startswith("type/")), 60):
            led += read(node, of[node], 8)
        for node in some([i for i in dict.fromkeys(led) if i.startswith("object/")], 25):
            said.append(f"==== type: {node}")
            said.append(ask("files", T.join([escape(node), "1", "bytes", "panel", ""])))
        p.stdin.close()
        p.wait(20)
        return settled(said)
    box = {l.split(T)[1]: [float(v) for v in l.split(T)[2:6]] for l in ix if l.startswith("b" + T)}
    parent = {l.split(T)[1]: l.split(T)[2] for l in ix if l.startswith("n" + T)}

    def place(i):  # boxes are relative to their parent's
        x = y = 0.0
        while i in box:
            x, y, i = x + box[i][0], y + box[i][1], parent.get(i, "")
        return x, y

    buckets = sorted(i for i in box if "/" in i)
    if buckets:
        b = buckets[len(buckets) // 2]
        (x, y), (w, h) = place(b), box[b][2:4]
        near = (x - 100, y - 100, x + w + 100, y + h + 100)
        for scale in (2.0, 8.0):
            view(*near, scale)
            view(*near, scale)
            ix = whole(f"close on {b}, scale {scale}")
        shown = sorted(l.split(T)[1] for l in ix if l.startswith("n" + T) and l.split(T)[2] == b)[:40]
        said.append(f"==== {grain or 'address'}: texts")
        said.append(ask("files", NL.join([b] + shown)))
        if shown:
            said.append(ask("files", shown[0] + T + "1"))  # a page of its bytes
        # what the editor reads of it: some chunks, their bucket, and the boxes that are not in one
        of = tabbed(ix)
        tops = [i for i in sorted(of) if i not in shown and i != b and not i.startswith("0x")]
        for node in some([i for i in shown if i in of], 6) + ([b] if b in of else []) + some(tops, 12):
            read(node, of[node], 12)
        view(*near, 8.0, "paused")
        other = buckets[len(buckets) // 3]
        (x, y), (w, h) = place(other), box[other][2:4]
        view(x - 100, y - 100, x + w + 100, y + h + 100, 8.0, "paused")
        ix = whole(f"paused, close on {other}")
        of = tabbed(ix)
        for node in some([i for i in sorted(of) if parent.get(i) == other or i == other], 3):
            read(node, of[node], 4, "paused")
        view(*far)
        whole("the pause ended, far")
    p.stdin.close()
    p.wait(20)
    return settled(said)

def steps(lines):
    """the lines of each step of the talk, by its heading"""
    of, title = {"": []}, ""
    for line in lines:
        if line.startswith("==== "):
            title = line
            while title in of:
                title += "'"
            of[title] = []
        else:
            of[title].append(line)
    return of

def differ(a, b):
    """what two talks don't have alike, as (step, line); a step with more lines than the other's is one difference, as
    nobody can say then which line is which"""
    a, b = steps(a), steps(b)
    out = []
    for title in list(a) + [t for t in b if t not in a]:
        x, y = a.get(title), b.get(title)
        if x is None or y is None or len(x) != len(y):
            out.append((title, -1))
        else:
            out += [(title, i) for i in range(len(x)) if x[i] != y[i]]
    return out

def told(lines, at):
    title, i = at
    of = steps(lines).get(title)
    return "(no such step)" if of is None else f"({len(of)} lines)" if i < 0 else of[i]

wrong = 0
for grain in ("address", "site", "type"):
    name = grain
    # a program not quite at rest (a collector's own time) is asked again: thrice at most. What a change broke differs
    # at the same place each time, and what the program does by itself hardly ever
    lasting = None
    for attempt in range(3):
        first, again, now = talk(old, grain), talk(old, grain), talk(new, grain)
        if not first and not now:
            break
        unsteady = set(differ(first, again))
        if differ(first, now):  # what differs between two runs of NEW says nothing either
            unsteady |= set(differ(now, talk(new, grain)))
        shaky = {title for title, i in unsteady if i < 0}
        at = [d for d in differ(first, now) if d not in unsteady and d[0] not in shaky]
        lasting = at = [d for d in at if lasting is None or d in lasting]
        if not at or len(unsteady) * 10 > len(first):
            break
    if not first and not now:
        continue  # a program with no map by type
    if len(unsteady) * 10 > len(first):
        print(f"{name}: not at rest ({len(unsteady)} of {len(first)} lines differ between two runs of one build): no verdict")
        continue
    print(f"{name}: {len(first)} lines, {len(at)} differ" + (f" ({len(unsteady)} unsteady, left out)" if unsteady else ""))
    for d in at[:5]:
        print("  " + d[0][:200])
        print("  old: " + told(first, d)[:300])
        print("  new: " + told(now, d)[:300])
    wrong += len(at)
sys.exit(1 if wrong else 0)
