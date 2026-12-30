#!/usr/bin/env python3
"""folders.py HEAPPOPOTAMUS CC: which folders a program is said to belong to (the last field of the answer to `open`): where its own code was
compiled, by its debug info, where its file is, and for a program without debug info also what it was given to run and where it runs.
Never the home itself, nor what isn't the user's to write to. Prints what is wrong; exits 1 if anything is."""
import os, re, shutil, subprocess, sys, tempfile

hp, cc = os.path.abspath(sys.argv[1]), sys.argv[2]
wrong = []
top = os.path.realpath(tempfile.mkdtemp())
home = os.path.join(top, "home")
env = os.environ | {"HOME": home}
unescape = lambda s: re.sub(r"\\(.)", lambda m: {"n": "\n", "t": "\t"}.get(m.group(1), m.group(1)), s)

def at(*parts):
    path = os.path.join(home, *parts)
    os.makedirs(path, exist_ok=True)
    return path

def told(program, *args, cwd):
    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, cwd=cwd, env=env)
    body = "\t".join([program, "", *args]).encode()
    p.stdin.write(b"open\t%d\n" % len(body) + body)
    p.stdin.flush()
    ok, size = p.stdout.readline().decode().rstrip("\n").split("\t")[:2]
    fields = [unescape(f) for f in p.stdout.read(int(size)).decode().split("\t")]
    p.stdin.close()
    p.wait()
    return fields[5].split("\n") if ok == "ok" and len(fields) == 6 and fields[5] else [] if ok == "ok" and len(fields) == 6 else fields

def expect(what, got, *want):
    if got != list(want):
        wrong.append(f"{what}: {got}, not {list(want)}")

try:
    src, build, bin, else_ = at("shop", "src"), at("shop", "build"), at("bin"), at("else")
    with open(os.path.join(src, "main.c"), "w") as f:
        f.write("#include <stdlib.h>\n#include <unistd.h>\nint main(void) { char *volatile p = malloc(9); sleep(60); free(p); return 0; }\n")
    for name, *flags in ("told", "-g"), ("untold", "-g0"):
        subprocess.run([cc, *flags, "../src/main.c", "-o", os.path.join(bin, name)], cwd=build, check=True, stderr=subprocess.DEVNULL)
    shutil.copy(os.path.join(bin, "untold"), home)
    expect("debug info", told(os.path.join(bin, "told"), cwd=else_), os.path.join(home, "shop"), bin)
    expect("none", told(os.path.join(bin, "untold"), cwd=else_), bin, else_)
    expect("a file it is given", told(os.path.join(bin, "untold"), "-x", "../shop/src/main.c", cwd=else_), bin, src, else_)
    expect("the home itself", told(os.path.join(home, "untold"), cwd=home))
    if os.geteuid() != 0:
        expect("not to be written to", told(os.path.join(home, "untold"), cwd="/usr" if os.path.isdir("/usr") else "/"))
    expect("each once", told(os.path.join(bin, "untold"), cwd=bin), bin)
    expect("a name of two lines", told(os.path.join(bin, "untold"), cwd=at("two\nlines")), bin)
finally:
    shutil.rmtree(top)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
