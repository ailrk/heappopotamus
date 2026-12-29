#!/usr/bin/env python3
"""node_types.py HEAPPOPOTAMUS NODE: a Node.js heap by type, where the numbers are known (toys/node/shop), and as V8 counts it itself
in a heap snapshot. Prints what is wrong; exits 1 if anything is."""
import collections, json, os, re, shutil, subprocess, sys, tempfile, time

hp, node = map(os.path.realpath, sys.argv[1:3])
shop = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "toys/node/shop")
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
wrong = []


def expect(what, ok, got=""):
    if not ok:
        wrong.append(f"{what}: {str(got)[:500]!r}")


def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T, "r": "\r"}.get(m[1], m[1]), s)


def escape(s):
    return s.replace("\\", "\\\\").replace(T, "\\t").replace(NL, "\\n")


class Session:
    """the window's side of a program that is started here"""

    def __init__(self, *args):
        self.p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, cwd=shop,
                                  env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state))
        self.ask("open", T.join([node, "type", *args]))
        self.nodes = {}

    def ask(self, word, body=""):
        b = body.encode()
        self.p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        self.p.stdin.flush()
        head = self.p.stdout.readline().decode().rstrip(NL).split(T)
        return self.p.stdout.read(int(head[1])).decode()

    def look(self):
        self.ask("refresh", NL + T.join(["0", "0", "30000", "30000", "3", "", "150"]))
        self.nodes, self.a = {}, {}
        for line in self.ask("index-delta", "0").split(NL):
            f = [unescape(x) for x in line.split(T)]
            if f[0] == "n":
                self.nodes[f[1]] = f[7]
            elif f[0] == "a":
                self.a[f[1], f[2]] = f[3]

    def until(self, name):
        for _ in range(100):
            time.sleep(0.2)
            self.look()
            if name in self.nodes:
                return
        expect(f"{name} is on the map", False, list(self.nodes)[:20])

    def page(self, *asked):
        """a page's text, and its spans"""
        f = self.ask("files", T.join(map(escape, asked))).rstrip(NL).split(T)
        return (unescape(f[2]), [l.split(T) for l in unescape(f[3]).split(NL)]) if len(f) > 3 else ("", [])

    def rows(self, kind):
        return list(dict.fromkeys(unescape(f[4]) for f in self.page(kind, "1", "values")[1] if len(f) > 4 and f[4].startswith("o@")))

    def panel(self, kind, row=0):
        """an object's panel; if the heap was collected as it was read, as the panel says, at the next look"""
        for _ in range(10):
            keys = self.rows(kind)
            said = self.page(kind, "1", "values", "panel", keys[row]) if row < len(keys) else ("", [])
            if "it is read again at the next look" not in said[0]:
                break
            time.sleep(0.5)
            self.look()
        return said

    def end(self):
        self.p.stdin.write(b"quit\t0\n")
        self.p.stdin.close()
        self.p.wait(30)


def fields(text):
    """{name: value} of an object's panel"""
    return {m[1]: m[2] for m in re.finditer(r"^ {1,2}(\S+) +(?:0x\S+ +\d+)? +\S+ +(.*?) *$", text.split("held by")[0], re.M)}


KNOWN = {"lib/people.js:Customer": 270, "lib/people.js:Gold": 30, "lib/people.js:Order": 1200, "{what, n}": 2400, "{what, n, note}": 1200,
         "shop.js:Held": 70, "tills:Till": 50}


def counts():
    """every class as often as it was made, and as V8 has it in a snapshot; whose each is"""
    snapshot = os.path.join(state, "s.heapsnapshot")
    p = subprocess.run([hp, "index", "--after", "5000", "--types", node, "--expose-gc", "shop.js", "gc", "snapshot", snapshot], cwd=shop,
                       capture_output=True, text=True, env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state))
    ours = {f[10]: f for f in (l.split(T) for l in p.stdout.split(NL)) if f[0] == "type" and len(f) == 11}
    got = {k: int(ours[k][3]) if k in ours else 0 for k in KNOWN}
    expect("each class and shape as often as it was made", got == KNOWN, {k: ours.get(k, [""] * 7)[3:7] for k in KNOWN if got[k] != KNOWN[k]})
    s = json.load(open(snapshot))
    names, kinds, at, wide = s["strings"], s["snapshot"]["meta"]["node_types"][0], s["snapshot"]["meta"]["node_fields"], len(
        s["snapshot"]["meta"]["node_fields"])
    theirs = collections.Counter(names[s["nodes"][i + at.index("name")]] for i in range(0, len(s["nodes"]), wide)
                                 if kinds[s["nodes"][i]] == "object")
    for k in ("lib/people.js:Order", "lib/people.js:Gold", "lib/people.js:Customer", "shop.js:Held", "tills:Till"):
        # (V8 has a class's prototype among its objects, by the name of the class or of the one it is made of)
        n = theirs[k.split(":")[1]] - got[k]
        expect(f"{k} as V8 counts it", 0 <= n <= 1, (theirs[k.split(":")[1]], got[k]))
    expect("whose each is", all(ours[k][1] == ("library" if k.startswith("tills") else "own") for k in KNOWN if k in ours), {k: ours[k][1] for k in KNOWN if k in ours})
    mine = [k for k, f in ours.items() if f[1] == "own" and not re.match(r"(lib/people|shop)\.js:|\{(what|plain|customers|Customer)\b", k)]
    expect("nothing of Node's is taken for the program's", not mine, mine)


def values():
    """what single objects say, in all the ways V8 keeps them"""
    s = Session("shop.js")
    s.until("type/lib/people.js:Gold")
    for _ in range(3):
        time.sleep(0.5)
        s.look()
    gold = fields(s.panel("type/lib/people.js:Gold")[0])
    expect("a class made of another: all fields, the private one, too", re.match(r'"customer-\d*0"$', gold.get("name", "")) and
           {"age", "best", "#points", "level"} <= set(gold) and gold["level"] == '"gold"', gold)
    said = next((i for i in s.nodes if i.startswith("type/{plain")), "")
    got = fields(s.panel(said)[0])
    meant = dict(plain='"an ordinary text"', wide='"日本語 ä 🦛"', joined='"left customer-0...............customer-1"', part=f'"{"x" * 30}"', whole="42",
                 below="-7", real="0.1", big="12345678901234567890n", yes="true", no="false", none="null", nan="NaN", far="1099511627776",
                 day="2024-02-29T12:30:00.000Z", like="/a+b/", sym="Symbol(mark)", list="3 of them", real_list="2 of them", fn="named()", arrow="arrow()",
                 bytes="10 bytes", typed="16 bytes", err='Error "went wrong"')
    meant["not"] = "undefined"
    expect("every kind of value", all(got.get(k) == v for k, v in meant.items()), {k: (v, got.get(k)) for k, v in meant.items() if got.get(k) != v})
    rows = s.page("type/Map", "1", "values")[0]
    text = next((t for t in (s.panel("type/Map", i)[0] for i in range(len(s.rows("type/Map")))) if '"size 0"' in t), "")
    expect("a map's entries by their keys", text.startswith("80 of them") and re.search(r'"size 31" +\S* +31', text), text[:300] or rows[:300])
    text, spans = s.panel("type/shop.js:functions without a name()", 3)  # (70 of one function; the others are the file's, together)
    expect("functions there is one of are a file's", "type/shop.js:functions()" in s.nodes and "type/shop.js:named()" not in s.nodes, [i for i in s.nodes if i.endswith("()")])
    expect("a closure's variable, and what it is", re.search(r"^ +held +\S*Held", text, re.M), text[:300])
    order = s.panel("type/lib/people.js:Order")[0]
    expect("who holds an order", "held by" in order and re.search(r"^Array +\[\d+\]", order, re.M), order[-400:])
    s.end()


def gaps():
    """where nothing is, nothing is told: not as an item, nor as one that couldn't be read"""
    s = Session("gaps.js")
    s.until("type/gaps.js:Group")
    for kind, value in ("List", '1, "three", 5'), ("Table", '"k0": 0, "k3": 3, "k4": 4, "k5": 5'), ("Group", '"x", "z"'):
        text = s.panel("type/gaps.js:" + kind)[0]
        expect(f"gaps.js: what is in the {kind}", re.search(r"^value\n" + re.escape(value) + "$", text, re.M), text[:600])
    s.end()


def after_collections():
    """as many as are kept, wherever collections put them: what stood in memory before, and isn't written over yet, is no object"""
    for how, rounds, each in ("minor", 2, 300), ("minor", 3, 300), ("minor", 5, 2000), ("major", 3, 2000), ("none", 1, 50000), ("minor", 20, 3000):
        out = subprocess.run([hp, "index", "--after", "2500", "--types", node, "--expose-gc", "kept.js", how, str(rounds), str(each)], cwd=shop, stdout=subprocess.PIPE,
                             stderr=subprocess.DEVNULL, text=True, errors="replace", env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state)).stdout
        ours = {f[10]: (int(f[3]), int(f[5])) for f in (l.split(T) for l in out.split(NL)) if f[0] == "type" and len(f) == 11}
        expect(f"kept.js {how} {rounds} {each}: all that is kept", ours.get("kept.js:Box") == (rounds * each, 0), ours.get("kept.js:Box"))
        expect(f"kept.js {how} {rounds} {each}: nothing thrown away is in use", ours.get("kept.js:Gone", (0, 0))[0] == 0, ours.get("kept.js:Gone"))


def held():
    """what is held in ways that are easily missed is in use, all of it"""
    out = subprocess.run([hp, "index", "--after", "2500", "--types", node, "--expose-gc", "held.js"], cwd=shop, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
                         errors="replace", env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state)).stdout
    ours = {f[10]: (int(f[3]), int(f[5])) for f in (l.split(T) for l in out.split(NL)) if f[0] == "type" and len(f) == 11}
    classes = re.findall(r"^class (\w+)", open(os.path.join(shop, "held.js")).read(), re.M)
    off = {c: ours.get(f"held.js:{c}") for c in classes if ours.get(f"held.js:{c}") != (300, 0)}
    expect(f"held.js: 300 of each of {len(classes)} classes", len(classes) > 9 and not off, off)


def threads():
    """what each thread that runs JavaScript has, new as it is: each has a heap of its own"""
    for turn in range(3):
        out = subprocess.run([hp, "index", "--after", "3000", "--types", node, "workers.js"], cwd=shop, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
                             errors="replace", env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state)).stdout
        ours = {f[10]: (int(f[3]), int(f[5])) for f in (l.split(T) for l in out.split(NL)) if f[0] == "type" and len(f) == 11}
        got = {c: ours.get(f"workers.js:{c}") for c in ("InMain", "InWorker")}
        expect(f"workers.js: what is kept in two threads, turn {turn}", set(got.values()) == {(4000, 0)}, got)


def many_shapes():
    """any number of shapes of plain objects takes no room from the classes that come after them"""
    s = Session("shapes.js")
    for _ in range(20):
        time.sleep(0.7)
        s.look()
        if "type/shapes.js:Late" in s.nodes:
            break
    expect("shapes.js: a class that came after 40,000 shapes", "  x5,000  " in s.nodes.get("type/shapes.js:Late", ""), [l for l in s.nodes.values() if "  x" in l][:8])
    s.end()


def beside_much():
    """whose a plain object is doesn't go by how much else there is: the program's own beside a package of 20,000 functions, and one of
    many files"""
    there = os.path.join(state, "beside")
    for name in "big", "files":
        os.makedirs(os.path.join(there, "node_modules", name))
    with open(os.path.join(there, "node_modules/big/index.js"), "w") as f:
        f.write("exports.f = [];\n" + "".join(f"exports.f.push(function f{i}() {{ return {i}; }});\n" for i in range(20000)))
    # (compiled as files are, and quicker: a script of its own each, more than the reader keeps in mind)
    with open(os.path.join(there, "node_modules/files/index.js"), "w") as f:
        f.write("const vm = require('vm');\nexports.f = [];\nfor (let i = 0; i < 20000; i++)\n"
                "    exports.f.push(vm.runInThisContext(`(function g${i}() { return ${i}; })`, { filename: `${__dirname}/file${i}.js` }));\n")
    with open(os.path.join(there, "mine.js"), "w") as f:
        f.write("globalThis.its = require(process.argv[2]);\nconst mine = [];\nfor (let i = 0; i < 1000; i++) mine.push({ colour: 'c' + i, weight: i, mineAlone: i });\n"
                "globalThis.mine = mine;\nsetInterval(() => {}, 1e9);\n")
    for name in "big", "files":
        out = subprocess.run([hp, "index", "--after", "5000", "--types", node, "mine.js", name], cwd=there, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                             text=True, errors="replace", env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state)).stdout
        ours = {f[10]: (f[1], int(f[3])) for f in (l.split(T) for l in out.split(NL)) if f[0] == "type" and len(f) == 11}
        functions = sum(n for k, (_, n) in ours.items() if k.startswith(name + ":") and k.endswith("()"))
        expect(f"beside the package `{name}`: its functions are its own", functions >= 20000, functions)
        expect(f"beside the package `{name}`: the program's objects are the program's", ours.get("{colour, weight, mineAlone}") == ("own", 1000),
               ours.get("{colour, weight, mineAlone}"))


def for_long():
    """a plain object's type is there in each look, not only in the first ones"""
    s = Session("shop.js")
    s.until("type/lib/people.js:Order")
    first, end, looks = {}, time.time() + 25, 0
    while time.time() < end:
        s.look()
        shapes = {i: l for i, l in s.nodes.items() if i.startswith("type/{")}
        first = first or shapes
        looks += 1
        time.sleep(0.4)
    many = lambda label: int((re.search(r"  x(\d[\d,]*)", label or "") or [0, "0"])[1].replace(",", ""))
    # (Node makes one or another itself meanwhile)
    off = [(first[i], shapes.get(i)) for i in first if abs(many(first[i]) - many(shapes.get(i))) > 5 + many(first[i]) / 20]
    expect(f"plain objects after {looks} looks as at first", first and not off, off[:4])
    s.end()


def of_a_cache(rest):
    """what a cache has thrown out isn't in use, though V8 hasn't swept it away yet; and a program that never rests is shown, too"""
    s = Session("cache.js", *([str(rest)] if rest else []))
    s.until("type/cache.js:Session")
    off, looks, grew = [], 0, set()
    for _ in range(30):
        time.sleep(0.5)
        s.look()
        got = [int(m[1].replace(",", "")) if (m := re.search(r"x([\d,]+)", s.nodes.get(f"type/cache.js:{c}", ""))) else 0 for c in ("Session", "Entry")]
        off += [] if got[0] >= 450 and got[1] >= 900 and (not rest or (got[0] <= 560 and got[1] <= 1120)) else [got]
        grew |= {i for i, layer in s.a if layer == "growing" and "cache.js:" in i}
    # (of one that never rests not each look catches a moment, and what was thrown out just now counts, too)
    expect(f"cache.js {rest}: what is thrown out isn't in use", len(off) <= (2 if rest else 15), off)
    expect(f"cache.js {rest}: only the leak is growing", not rest or grew == {"type/cache.js:Leaked"}, grew)
    s.end()


def at_work():
    """400,000 orders thrown away each second, and a leak: every type in every look, only the leak growing; one that is followed is
    found again"""
    s = Session("shop.js", "busy")
    s.until("type/shop.js:Session")
    missing, grew, off, followed = [], set(), [], None
    for k in range(80):
        if k >= 20 and "type/shop.js:Session" in grew:
            break
        time.sleep(0.6)
        s.look()
        missing += [(k, n) for n in [*KNOWN, "shop.js:Session"] if "type/" + n not in s.nodes and not n.startswith("tills")]
        n = int((re.search(r"x([\d,]+)", s.nodes.get("type/lib/people.js:Order", "")) or [0, "0"])[1].replace(",", ""))
        off += [] if 1200 <= n <= 12000 else [(k, n)]  # (4,000 more come every 10 ms; some outlive a collection before they are garbage)
        grew |= {i for i, layer in s.a if layer == "growing"}
        if k == 5:
            followed = s.rows("type/lib/people.js:Gold")[0]
            first = fields(s.page("type/lib/people.js:Gold", "1", "values", "panel", followed)[0])
    expect("each type in each look", not missing, missing)
    expect("those in use are there, and nearly all that is thrown away isn't", not off, off)
    own = {i for i in grew if i.startswith("type/") and (".js:" in i or i.startswith("type/{"))}
    expect("what leaks is said to be growing, and nothing else of the program's", own == {"type/shop.js:Session"}, own)
    then = fields(s.page("type/lib/people.js:Gold", "1", "values", "panel", followed)[0])
    expect("one that is followed is the same after collections", first.get("name") and first["name"] == then.get("name"), (first, then))
    s.end()


def crowd():
    """36,000 classes, more than are told apart: those left over are told as such, and nobody's else"""
    code = os.path.join(state, "crowd.js")
    with open(code, "w") as f:
        f.write("globalThis.keep = [];\n" + "".join(f"class K{i} {{ constructor() {{ this.i = {i}; }} }} keep.push(new K{i}(), new K{i}());\n"
                                                    for i in range(36000)) + "gc(); gc(); setInterval(() => {}, 1e6);\n")
    s = Session("--expose-gc", code)
    others = "type/others, of too many types to tell apart"
    kept = left = 0
    looks = []
    for _ in range(40):  # (it makes them for a while)
        s.look()
        n = {i: int(m[1].replace(",", "")) for i, name in s.nodes.items() for m in [re.search(r"  x([\d,]+)", name)] if m}
        kept, left = sum(k for i, k in n.items() if re.search(r"crowd\.js:K\d+$", i)), n.get(others, 0)
        looks.append((kept, left))
        # (V8's own objects and Node's stand under their types, however many classes there are)
        if 20000 < kept < 72000 <= kept + left < 72100:
            break
        time.sleep(0.5)
    else:
        expect("of too many classes each object is counted, and those left over under a name of their own", False,
               (subprocess.run([node, "--version"], capture_output=True, text=True).stdout.strip(), looks[-4:]))
    s.end()


counts()
values()
gaps()
after_collections()
held()
threads()
many_shapes()
beside_much()
for_long()
of_a_cache(0)
of_a_cache(20)
at_work()
crowd()
shutil.rmtree(state, ignore_errors=True)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
