#!/usr/bin/env python3
"""could_open.py HEAPPOPOTAMUS PROPS CC: what lopan's new tab is told of the programs that run (`places`), and the start time that a row
has with its pid. The list itself is asked of props, for heappopotamus gives none without the rights to attach. Nothing is attached to.
Prints what is wrong; exits 1 if anything is."""
import os, re, shutil, subprocess, sys, tempfile

hp, props, cc = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), sys.argv[3]
wrong, running = [], []
top = os.path.realpath(tempfile.mkdtemp())
home = os.path.join(top, "home")
env = os.environ | {"HOME": home, "XDG_STATE_HOME": top}
may_attach = os.geteuid() == 0 or "security.capability" in os.listxattr(hp)

def expect(what, right, got=""):
    if not right:
        wrong.append(f"{what}: {got}")

def rows(most=5000):
    out = subprocess.run([props, "running", str(most)], stdout=subprocess.PIPE, env=env, check=True).stdout.decode()
    return [line.split("\t") for line in out.splitlines()]

def run(program, *args, cwd):
    p = subprocess.Popen([program, *args], cwd=cwd, stdout=subprocess.PIPE)
    running.append(p)
    p.stdout.readline()
    return p.pid

def ask(p, word, body):
    body = body.encode()
    p.stdin.write(b"%s\t%d\n" % (word.encode(), len(body)) + body)
    p.stdin.flush()
    ok, size = p.stdout.readline().decode().split("\t")
    return ok, p.stdout.read(int(size)).decode()

def serve(*before):
    return subprocess.Popen([*before, hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env)

def once(word, body, *before):
    p = serve(*before)
    said = ask(p, word, body)
    p.stdin.close()
    p.wait()
    return said

began = lambda pid: open(f"/proc/{pid}/stat").read().rsplit(")", 1)[1].split()[19]

try:
    shop, odd = os.path.join(home, "shop"), os.path.join(home, "od‮d")
    os.makedirs(shop), os.makedirs(odd)
    source = os.path.join(shop, "toy.c")
    with open(source, "w") as f:
        f.write("#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <unistd.h>\nint main(void) { char *volatile p = malloc(30 << 20); "
                "memset(p, 1, 30 << 20); puts(\"up\"); fflush(stdout); sleep(120); return p[5]; }\n")
    toy = os.path.join(shop, "toy")
    subprocess.run([cc, "-g", source, "-o", toy], check=True, stderr=subprocess.DEVNULL)
    others = [os.path.join(shop, name) for name in ("-toy", "t​oy", "t\noy")]
    for path in others:
        shutil.copy(toy, path)
    one = run(toy, "--password", "sesame", cwd=shop)
    at_home, unseen = run(toy, cwd=home), run(toy, cwd=odd)
    never = {run(path, cwd=shop) for path in others}
    p = serve()
    ok, said = ask(p, "open", toy + "\t")
    opened = int(re.search(r"\(pid (\d+)\)", said)[1])
    told = rows()
    by = {int(row[2]): row for row in told}
    expect("a row", one in by and re.fullmatch(r"in shop, runs for \d+ s, 30 MB", by[one][1]) and by[one][0] == "toy" and by[one][3] == began(one), by.get(one))
    expect("at home, no folder", at_home in by and by[at_home][1].startswith("runs for "), by.get(at_home))
    expect("a folder that can't be written", unseen in by and by[unseen][1].startswith("runs for "), by.get(unseen))
    expect("names that can't be seen, or begin with -", not never & set(by), [by[x] for x in never & set(by)])
    expect("what a heappopotamus has open, or is", opened not in by and p.pid not in by, (by.get(opened), by.get(p.pid)))
    expect("what it runs in", os.getpid() not in by and os.getppid() not in by)
    expect("a command line", "sesame" not in str(told))
    if os.geteuid() != 0: # (root may write everywhere)
        where = [os.access(os.path.dirname(os.path.realpath(f"/proc/{row[2]}/exe")), os.W_OK) for row in told if os.path.exists(f"/proc/{row[2]}/exe")]
        expect("one's own first", where == sorted(where, reverse=True), where)
    p.stdin.close()
    p.wait()
    expect("no more than asked for", len(rows(2)) == 2)
    for _ in range(4):
        run(toy, cwd=shop)
    alike = [row for row in rows() if row[0] == "toy" and row[1].startswith("in shop")]
    expect("three alike at most", len(alike) == 3, alike)

    ok, said = once("places", "20")
    fields = [line.split("\t") for line in said.splitlines()]
    expect("places", ok == "ok" and all(len(row) == 6 and row[2] == "attaches" and row[4] == "--started" for row in fields) and (may_attach or not fields), (ok, said))
    if subprocess.run(["unshare", "-r", "true"], stderr=subprocess.DEVNULL).returncode == 0:
        expect("places, with rights that are of no use", once("places", "20", "unshare", "-r") == ("ok", ""))
    ok, said = once("open", f"{one}\t\t--started\t{int(began(one)) + 1}")
    expect("a number given away", ok == "no" and "another has its number now" in said, (ok, said))
    ok, said = once("open", f"{one}\t\t--started\tx")
    expect("no start time", ok == "no" and "--started wants" in said, (ok, said))
    if not may_attach: # (it goes as far as the rights: nothing is attached to here)
        ok, said = once("open", f"{one}\t\t--started\t{began(one)}")
        expect("the one that was meant", ok == "no" and "just caps" in said, (ok, said))
finally:
    for p in running:
        p.kill()
        p.wait()
    shutil.rmtree(top)
print("; ".join(wrong), end="")
sys.exit(1 if wrong else 0)
