#!/usr/bin/env python3
"""code.py CODE PROGRAM SOURCE: where chunks come from in the source, and what comes from a line, of tests/code_from.cc: CODE is
tests/code.c. Prints what isn't so"""
import re, subprocess, sys

code, program, source = sys.argv[1:]
at = {}
for n, line in enumerate(open(source), 1):
    word = re.search(r"// at: (\w+)", line)
    if word:
        at[word[1]] = n

# what is asked: a line (or lines) and maybe a name -> chunks' stacks by it, those by way of something nearer, and a word
ASKED = [
    ((at["wrapper"],) * 2, "", (1, 0), "alive"),
    ((at["leaf"],) * 2, "", (1, 0), "alive"),        # (the wrapper is nearer, but doesn't count)
    ((at["put"],) * 2, "", (0, 1), "alive"),         # leaf_new is nearer, put into hub_new or not
    ((at["hub"],) * 2, "", (1, 0), "alive"),
    ((at["head"], at["put"]), "hub_new", (1, 1), "alive"),
    ((at["main"],) * 2, "", (0, 2), "alive"),
    ((at["pooled"],) * 2, "", (1, 0), "alive"),      # a pool of T hands on what it is asked for
    ((at["lambda"],) * 2, "", (1, 0), "alive"),
    ((at["small"],) * 2, "", (2, 0), "alive"),
    ((at["side"],) * 2, "", (1, 0), "alive"),         # (small is a wrapper, too)
    ((at["block"],) * 2, "", (1, 0), "alive"),
    ((at["gone"],) * 2, "", (0, 0), "nothing alive"),
    ((at["gone_head"], at["gone"]), "gone", (0, 0), "nothing alive"),
    ((1, 3), "", (0, 0), "no code"),
    ((1, 3), "leaf_new", (1, 0), "alive moved"),     # the line has moved: by its name
    ((1, 3), "numbers", (0, 0), "no code"),          # two are called so: nobody knows which is meant
    ((at["second"] - 1, at["second"]), "numbers", (1, 0), "alive"),
    ((0, 0), "", (8, 0), "alive"),
]
asked = "".join(f"{source} {a} {b} {name}\n" for (a, b), name, _, _ in ASKED) + "/no/such/file.cc 1 9\n"
run = subprocess.run([code, "700", program], input=asked, capture_output=True, text=True, timeout=120)
if run.returncode:
    print(f"code: {run.returncode} {run.stderr[-600:]}")
lines = [l.split("\t") for l in run.stdout.splitlines()]

answers = [l for l in lines if l[0] == "asked"]
if len(answers) != len(ASKED) + 1:
    print(f"{len(answers)} answers of {len(ASKED) + 1}")
for ((a, b), name, (here, through), word), l in zip(ASKED, answers):
    is_ = (int(l[5].split()[1]), int(l[6].split()[1]))
    says = l[-1] + (" moved" if "moved" in l else "")
    if is_ != (here, through) or says != word:
        print(f"lines {a}-{b} {name}: {is_} {says}, and it is {(here, through)} {word}")
if answers and answers[-1][-1] != "no such file":
    print(f"a file that isn't there: {answers[-1][-1]}")

# what is said of each stack's chunks: the nearest first, with the function; and last what only wraps malloc
of = {}
for l in lines:
    if l[0] == "of":
        of.setdefault(l[1], []).append((l[2].rsplit("/", 1)[-1], int(l[3]), l[4]))
own = source.rsplit("/", 1)[-1]
said = {tuple(p[1:] for p in places if p[0] == own) for places in of.values()}
for want in (
    ((at["leaf"], "leaf_new"), (at["put"], "hub_new"), (at["main"], "main"), (at["wrapper"], "my_memory")),
    ((at["hub"], "hub_new"), (at["main"], "main")),
    ((at["pooled"], "main"), (at["pool"], "some")),
):
    if want not in said:
        print(f"nobody says {want}; said is {sorted(said)}")
if not any(places and places[0] == (at["lambda"], "main") for places in said):
    print(f"the lambda isn't main's: {sorted(said)}")
back = re.search(r"back: (\d+) places asked, (\d+) wrong", run.stderr)
if not back or int(back[1]) < 10 or int(back[2]):
    print(f"back: {run.stderr[-600:]}")
if source not in [l[1] for l in lines if l[0] == "file"]:
    print("its own file isn't among the files")
# the same as ranges of addresses, stack by stack and stretch by stretch
steps = [l for l in lines if l[0] == "ranges"]
if len(steps) != 1 or int(steps[0][1]) < 10 or int(steps[0][2]):
    print(f"ranges, by stack: {steps} {run.stderr[-600:]}")
stretches = re.findall(r"ranges: (\S+): (\d+) stretches, (\d+) addresses asked, (\d+) wrong", run.stderr)
if not any(s[0] == program.rsplit("/", 1)[-1] and int(s[1]) and int(s[2]) for s in stretches) or any(int(s[3]) for s in stretches):
    print(f"ranges, by stretch: {stretches} {run.stderr[-600:]}")
