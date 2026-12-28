#!/usr/bin/env python3
"""cpp_values.py HEAPPOPOTAMUS VALUES...: each kind of value of C++'s library in one line (toys/values.cpp, each VALUES built from
it another way, or with another library: they read the same). Prints what is wrong; exits 1 if anything is."""
import os, subprocess, sys

known = r"""
empty=""
brief="short"
edge15="aaaaaaaaaaaaaaa"
edge22="bbbbbbbbbbbbbbbbbbbbbb"
edge23="ccccccccccccccccccccccc"
full="dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd"
bytes="été"
none=[]
few=[1, 2]
nested=[[1, 2, 3, ...], [], [5]]
points=[{0, 0}, {1, -1}, {2, -2}, ...]
nolist=[]
words=["one", "two", "three", ...]
noqueue=[]
turned=[2500, 2501, 2502, ...]
bigs=[{21, [0, 0, 0, ...]}, {22, [0, 0, 0, ...]}, {23, [0, 0, 0, ...]}, ...]
front=["a", "b", "c"]
nomap={}
map={0: "v0", 1: "v1", 2: "v2", ...}
multi={0: 9, 1: 1, 1: 2}
set={10, 20, 30, ...}
ranked={4: 4, 3: 3, 2: 2, ...}
wide={4: {5, 6}}
nohash={}
hash={"key": 5}
hashset={77}
hashmulti={3: 4}
noopt=none
opt=0
optpoint.x=1
optpoint.y=2
opttext="in it"
optlist=[4, 5]
first=3
second="text"
third.x=7
third.y=8
nouniq=null
uniq={3, 4}
noshared=null
shared={5, 6}
weak={5, 6}
taken="a text that was taken ov"...
queue.c=[8, 9]
heap.c=[5, 1]
pair.first=6
pair.second="six"
lists={"l": [1, 2]}
tree.n=1
tree.below={2: {2, {3: Tree}}}
last=99
""".strip().split("\n")
wrong = []
for program in sys.argv[2:]:
    out = subprocess.run([sys.argv[1], "index", "--after", "1200", "--values", "All", program], capture_output=True, text=True, errors="replace").stdout
    said = {f[1]: f[2] for f in (line.split("\t") for line in out.split("\n")) if f[0] == "field"}
    for want in known:
        name, value = want.split("=", 1)
        if said.get(name) != value:
            wrong.append(f"{os.path.basename(program)}: {name} is {said.get(name)!r} and not {value!r}")
print("\n".join(wrong))
sys.exit(bool(wrong))
