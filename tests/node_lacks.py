#!/usr/bin/env python3
"""node_lacks.py HEAPPOPOTAMUS NODE [all]: a Node.js whose V8 doesn't say one of the constants that runtimes/node.c needs, as the next version may
not: its heap isn't read by type, that is said with the constant's name, and nothing is counted. In a copy of NODE, where the constant's
name is another. A few of them; all: each that node.c asks for. Prints what is wrong; exits 1 if anything is."""
import mmap, os, re, shutil, subprocess, sys, tempfile

hp, node = map(os.path.realpath, sys.argv[1:3])
here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
source = open(os.path.join(here, "runtimes/node.c")).read()
T, NL = "\t", "\n"
wrong = []

# as they are asked for: by the whole name; a field, whatever its type is called; a class; a type
asked = [("v8dbg_" + x + "\0", x) for x in re.findall(r'v8k(?:_in)?\(v, "(\w+)"', source)]
asked += [("v8dbg_class_" + x + "__", x) for x in re.findall(r'v8k_ref\(v, "(\w+)"', source)]
kinds = source[source.index("} const kinds[] = {"):]
asked += [("v8dbg_type_" + x + "__", x) for x in re.findall(r'\{ "(\w+)", ', kinds[:kinds.index("};")])]
asked = list(dict.fromkeys(asked))
if len(asked) < 90:
    wrong.append(f"only {len(asked)} constants are found in node.c: how are they asked for now?")
if "all" not in sys.argv[3:]:
    few = "JSFunction__prototype_or_initial_map", "class_Map__instance_type__uint16_t", "prop_index_shift", "JSMap"
    asked = [x for x in asked if x[1] in few]
    if len(asked) != len(few):
        wrong.append(f"not asked for any more: {set(few) - {x[1] for x in asked}}")

state = tempfile.mkdtemp()
copy = os.path.join(state, "node")
shutil.copyfile(node, copy)
os.chmod(copy, 0o700)


def places(name):
    with open(copy, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
        return [x.start() + 1 for x in re.finditer(re.escape(b"\0" + name.encode()), m)]


def write(at, what):
    with open(copy, "r+b") as f:
        for x in at:
            f.seek(x)
            f.write(what)


def told():
    """(the program's own classes with their numbers, all that is said)"""
    r = subprocess.run([hp, "index", "--after", "1200", "--types", copy, "shop.js"], cwd=os.path.join(here, "toys/node/shop"), stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True, errors="replace", env=dict(os.environ, XDG_STATE_HOME=state, XDG_CONFIG_HOME=state))
    return {f[10]: int(f[3]) for f in (l.split(T) for l in r.stdout.split(NL)) if f[0] == "type" and len(f) == 11}, r.stdout


counted, said = told()
if counted.get("lib/people.js:Gold") != 30:
    wrong.append(f"with all of them it is read: {said[:300]!r}")
for name, short in asked:
    at = places(name)
    if not at:
        wrong.append(f"{short}: this Node hasn't got it, and nothing was said")
        continue
    write(at, b"w")
    counted, said = told()
    write(at, b"v")
    if counted or "this version of Node isn't read: its V8 doesn't say " not in said:
        wrong.append(f"without {short}: {len(counted)} types are counted, said: {[l[:200] for l in said.split(NL) if 'Node' in l][:3]}")
shutil.rmtree(state)
print(NL.join(wrong), end="")
sys.exit(1 if wrong else 0)
