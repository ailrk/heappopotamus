#!/usr/bin/env python3
"""late.py HEAPPOPOTAMUS TOLD CC: an allocator (a spec's, known by a function) that the program has only after
the first look is found all the same: a wrapper's, which starts the program in its place after a while (toys/told.c),
and one in a library that is loaded late. Seen by the spec's helper, which names a region. Prints what is
wrong; exits 1 if anything is."""
import os, subprocess, sys, tempfile, time

hp, told, cc = sys.argv[1:4]
T, NL = "\t", "\n"
wrong = []
d = tempfile.mkdtemp()
specs = os.path.join(d, "config", "heappopotamus", "allocators")
os.makedirs(specs)


def script(name, text):
    path = os.path.join(d, name)
    open(path, "w").write(text)
    os.chmod(path, 0o755)
    return path


helper = script("helper", """#!/bin/sh
sed -n 's/^\\([0-9a-f]*\\)-\\([0-9a-f]*\\) .*\\[vvar\\]$/region \\1 \\2 told by the helper/p' "/proc/$1/maps"
""")
open(os.path.join(specs, "late.spec"), "w").write(f"allocator late\ndetect user_new late_new\nhelper {helper}\n")


def follow(what, program, *argv):
    """opened, looked at, then told to go on: is the allocator found?"""
    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                         env=dict(os.environ, XDG_STATE_HOME=d, XDG_CONFIG_HOME=os.path.join(d, "config")))

    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        head = p.stdout.readline().decode().rstrip(NL)
        return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

    def found():
        ask("refresh", NL + T.join(["0", "0", "30000", "30000", "9", "", "150"]))
        return "told by the helper" in ask("index-delta", "0")

    ask("open", T.join([program, "address", *argv]))
    time.sleep(0.5)
    if found():
        wrong.append(f"{what}: found before it is there")
    open(os.path.join(d, "go"), "w").close()
    until = time.time() + 8
    while not found():
        if time.time() > until:
            wrong.append(f"{what}: not found after it came")
            break
        time.sleep(0.3)
    p.stdin.close()
    p.wait(20)
    os.remove(os.path.join(d, "go"))


fifo = os.path.join(d, "fifo")
os.mkfifo(fifo)
hold = os.open(fifo, os.O_RDWR)  # the toy waits for what it is told
follow("a wrapper", script("wrapper", f'#!/bin/sh\nwhile ! [ -e {d}/go ]; do sleep 0.1; done\nexec {told} "$@"\n'), fifo, os.path.join(d, "answers"))

open(os.path.join(d, "late.c"), "w").write("int late_new(void) { return 1; }\n")
open(os.path.join(d, "loads.c"), "w").write(f"""#include <dlfcn.h>
#include <unistd.h>
int main(void) {{
    while (access("{d}/go", F_OK))
        usleep(50000);
    void *late = dlopen("{d}/late.so", RTLD_NOW);
    for (;;)
        sleep(late ? 1 : 2);
}}
""")
subprocess.run([*cc.split(), "-shared", "-fPIC", "-o", f"{d}/late.so", f"{d}/late.c"], check=True)
subprocess.run([*cc.split(), "-o", f"{d}/loads", f"{d}/loads.c", "-ldl"], check=True)
follow("a library", f"{d}/loads")
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
