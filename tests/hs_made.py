#!/usr/bin/env python3
"""hs_made.py HEAPPOPOTAMUS PLUGIN PROGRAM PROGRAM_WITH_MAP: which lines of a Haskell program made its values (toys/hs/Types.hs, built
without GHC's table of places and with it). PLUGIN: tests/ghc_rt.c, built. Prints what is wrong; exits 1 if anything is."""
import os, shutil, subprocess, sys, tempfile, time

hp, plugin, plain, mapped = sys.argv[1:5]
T, NL = "\t", "\n"
state = tempfile.mkdtemp()
os.makedirs(state + "/runtimes")
shutil.copy(plugin, state + "/runtimes/ghc.so")
source = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "toys", "hs", "Types.hs")).read().split(NL)
at = lambda text: next(i + 1 for i, l in enumerate(source) if text in l)
wrong = []


def expect(what, ok, got=""):
    if not ok:
        wrong.append(f"{what}: {str(got)[:500]!r}")


def asked(program):
    told = state + "/told"
    if os.path.exists(told):
        os.remove(told)
    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=state, HEAPPOPOTAMUS_RUNTIMES=state + "/runtimes", HS_TOLD=told,
                                  HS_PLACES="main:Main.Node" + NL + "main:Main.Account" + NL + NL))

    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        return p.stdout.read(int(p.stdout.readline().split(b"\t")[1]))

    ask("open", os.path.abspath(program) + T + "type")
    types, places, said, made, told_wrong, seen = {}, {}, {}, {}, [], []
    for _ in range(60):
        time.sleep(0.5)
        ask("refresh", NL + T.join(["0", "0", "30000", "30000", "2", "", "150"]))
        if not os.path.exists(told):
            continue
        types, places, said, made, told_wrong, seen = {}, {}, {}, {}, [], []
        for line in open(told, errors="replace"):
            f = line.rstrip(NL).split(T)
            if f[0] == "T":
                types[f[1]] = f[2], int(f[3]), int(f[4])
            elif f[0] == "S":
                said[f[1]] = f[3]
            elif f[0] == "P":  # asked for; type, module, function, file, line, whose, count, bytes
                places.setdefault(f[1], []).append((f[2], f[3], f[4], os.path.basename(f[5]), int(f[6]), int(f[8]), int(f[9])))
            elif f[0] == "M":
                made.setdefault(f[1], []).append(f[2])
            elif f[0] == "X":
                told_wrong.append(f[1])
            elif f[0] == "K":  # types, lines with a count, objects, what was followed; types that were moved meanwhile
                seen = [int(n) for n in f[1:]]
        if types.get("main:Main.Account", (0, 0))[1] == 3000 and "" in said and seen and not seen[4]:
            break
    p.stdin.write(b"quit\t0\n")
    p.stdin.close()
    p.wait(10)
    expect("what each line made, object by object", not told_wrong, told_wrong)
    expect("nothing was moved meanwhile, and there was much to compare", seen and seen[4] == 0 and seen[0] > 10 and seen[2] > 20000 and seen[3] > 5, seen)
    expect("lines with a count, with the table only", bool(seen and seen[1] > 3) == (program == mapped), seen)
    return types, places, said, made


# without the table: no line, and what would tell it; by module all the same
types, places, said, made = asked(plain)
expect("plain: Node, no line", places.get("main:Main.Node") == [("main:Main.Node", "Main", "", "", 0, 40000, 1280000)], places.get("main:Main.Node"))
expect("plain: which flags", "-finfo-table-map" in said.get("", "") and "-fdistinct-constructor-tables" in said[""], said)
expect("plain: an object says nothing", set(made["main:Main.Node"]) == {""}, made)
# with it: the lines
types, places, said, made = asked(mapped)
node, account = at("otherwise = let m"), at("accounts = Map.fromList")
expect("mapped: Node's line", places.get("main:Main.Node") == [("main:Main.Node", "Main", "grown.m", "Types.hs", node, 40000, 1280000)], places.get("main:Main.Node"))
expect("mapped: Account's line", [p[1:6] for p in places.get("main:Main.Account", [])][:1] == [("Main", "main.accounts", "Types.hs", account, 3000)], places.get("main:Main.Account"))
expect("mapped: an object's", set(made["main:Main.Node"]) == {f"grown.m, Types.hs:{node}"}, made)
put_off = [p for p in places[""] if p[4] == at("putOff n = Lazy") and p[0].startswith("thunk ")]
expect("mapped: what is put off", [p[5] for p in put_off] == [5000], put_off)
# all of them together are what the types say
for key, (_, count, size) in types.items():
    mine = [p for p in places[""] if p[0] == key]
    if key.startswith(("main:", "containers")):
        expect(f"mapped: {key} adds up", (sum(p[5] for p in mine), sum(p[6] for p in mine)) == (count, size), [mine, count, size])
shutil.rmtree(state, ignore_errors=True)
print("; ".join(wrong)[:4000], end="")
sys.exit(1 if wrong else 0)
