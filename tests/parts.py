"""parts.py BASE [HEAD]: the parts of tests/run.sh that a change touches, for `ONLY="..." sh tests/run.sh dist`: one line, `all` for the whole
suite, or `none`. Why, file by file, on stderr. Without HEAD: the tree as it lies here. What isn't known for certain is `all`: the code
in src/ is under everything. A release has the whole suite, whatever this says.
parts.py: the parts there are.
parts.py share N OF: a share of them, for a machine of its own: each part is in one, and they take about as long."""
import os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORDS = re.compile(r"(README|CHANGELOG|LICENSE)[^/]*$|docs/|\.github/|\.gitignore$|\.envrc$")
# a runtime's reader is tried by the part of its name, by the one that has it read badly, by the one that loads them all, and by these
RUNTIMES = {"python": "ghc views", "ghc": "views", "go": "grains dwarf", "ocaml": "", "jvm": "", "php": "", "beam": "", "node": "", "dotnet": ""}
# a language's library, by debug info: by its own part, by the one that loads them all, and by these
LANGUAGES = {"cpp": "rust dwarf", "rust": "", "go": "grains dwarf"}
# (a stack is on every map: runtimes/stack.c is under all of them, as src/ is)
# a language's programs, some built by the justfile, under other names; the bad reads are tried on what its part built
BUILT = {"toys/hs/": "ghc views", "toys/ml/": "ocaml", "toys/go/": "go grains", "toys/java/": "jvm", "toys/php/": "php", "toys/erlang/": "beam",
         "toys/node/": "node", "toys/dotnet": "dotnet"}
APART = re.compile(r"tests/(props\.c|prop\.h|search\.c|golden/)")  # run by `just test` before the suite, each time

# seconds, of the longest (with the sanitizers and all languages, December 2026); any other is taken for a short one
TAKES = {"jvm": 640, "ghc": 480, "node": 430, "views": 560, "types": 395, "python": 210, "walked": 165, "dotnet": 160, "rust": 120, "dwarf": 155,
         "go": 70, "cpp": 65, "halt": 235, "attach": 60, "badreads": 60, "tight": 45, "php": 40, "ocaml": 35}
SHORT = 15


def git(*what):
    return subprocess.run(["git", "-C", ROOT, *what], capture_output=True, text=True, errors="replace", check=True).stdout


def read(path, at=None):
    if at:
        return subprocess.run(["git", "-C", ROOT, "show", f"{at}:{path}"], capture_output=True, text=True, errors="replace").stdout
    try:
        return open(os.path.join(ROOT, path), errors="replace").read()
    except OSError:
        return ""


def cut(text):
    """each part's lines, those of one name together"""
    parts, name = {}, "start"
    for line in text.split("\n"):
        if line.startswith("section="):
            name = line[8:]
        parts[name] = parts.get(name, "") + line + "\n"
    return parts


def with_helpers(parts):
    """each part with the functions of the suite's beginning that it calls: what those name, it uses"""
    helpers = re.findall(r"^(\w+)\(\) \{\n(.*?)^\}", parts["start"], re.M | re.S)
    start = re.sub(r"^\w+\(\) \{\n.*?^\}|^#.*?$", "", parts["start"], flags=re.M | re.S)
    return {n: start if n == "start" else t + "".join(b for h, b in helpers if re.search(rf"(?<![\w-]){h} ", t)) for n, t in parts.items()}


def named(path, parts, files):
    """the parts that name a file of the tests, or one that names it (a script that starts it, a file that includes it)"""
    seen, ask, found = {path}, [path], set()
    while ask:
        one = ask.pop()
        base = os.path.basename(one)
        word = re.compile(r"(?<![\w.-])" + re.escape(base) + r"(?![\w-])")
        stem = re.compile(r"^\s*(?:import|from) .*\b" + re.escape(base[:-3]) + r"\b", re.M) if base.endswith(".py") else None
        inside = [w for w in [os.path.dirname(one)] if w not in ("tests", "toys")]  # (a folder built or read as one)
        for name, text in parts.items():
            if word.search(text) or any(w in text for w in inside):
                found.add(name)
        for other, text in files.items():
            if other not in seen and (word.search(text) or stem and stem.search(text)):
                seen.add(other)
                ask.append(other)
    return found


def touched(path, parts, before, files):
    if path == "tests/run.sh":
        old = cut(before)
        differ = {n for n in {*parts, *old} if parts.get(n) != old.get(n)}
        return {"all"} if differ & {"start", "end"} else differ & {*parts}
    if path == "tests/parts.py" or WORDS.match(path) or APART.match(path):
        return set()
    m = re.fullmatch(r"runtimes/(\w+)\.(c|h)", path)
    if m and m[1] in RUNTIMES and m[2] == "c":
        return {m[1], "badreads", "allocators", *RUNTIMES[m[1]].split()}
    if m and m[2] == "h":
        by = [r for r in os.listdir(f"{ROOT}/runtimes") if f'"{m[1]}.h"' in read(f"runtimes/{r}")]
        return set().union(*(touched(f"runtimes/{r}", parts, before, files) for r in by)) or {"all"}
    m = re.fullmatch(r"languages/(\w+)/\w+\.(c|h)", path)
    if m and m[1] in LANGUAGES:
        return {m[1], "allocators", *LANGUAGES[m[1]].split()}
    for folder, names in BUILT.items():
        if path.startswith(folder):
            return {*names.split(), "badreads"}
    if path.startswith(("tests/", "toys/")) and path not in ("toys/toy.c", "toys/typed.c", "toys/still.c"):
        return named(path, with_helpers(parts), files) - {"end"} or {"all"}
    return {"all"}


def share(names, n, of):
    """the longest first, each to who has least to do; and the bad reads to everyone: they are tried on what the others built"""
    shares = [[0, []] for _ in range(of)]
    for name in sorted(names, key=lambda x: -TAKES.get(x, SHORT)):
        if name != "badreads":
            least = min(shares, key=lambda x: x[0])
            least[0] += TAKES.get(name, SHORT)
            least[1].append(name)
    return [x for x in names if x in shares[n - 1][1] or x == "badreads"]


def main():
    parts = cut(read("tests/run.sh"))
    names = [n for n in parts if n not in ("start", "end")]
    if len(sys.argv) < 2:
        print(*names)
        return
    if sys.argv[1] == "share":
        n, of = int(sys.argv[2]), int(sys.argv[3])
        if not 1 <= n <= of:
            sys.exit(f"there is no share {n} of {of}")
        print(*share(names, n, of))
        return
    base, head = sys.argv[1], sys.argv[2:]
    changed = git("diff", "--name-only", "--no-renames", base, *head).split("\n")
    if not head:
        changed += git("ls-files", "--others", "--exclude-standard").split("\n")
    changed = [c for c in changed if c]
    files = {f: read(f) for f in git("ls-files", "tests", "toys").split("\n") if f and f not in ("tests/run.sh", "tests/parts.py")}
    want = set()
    for path in changed:
        got = touched(path, parts, read("tests/run.sh", base), files)
        if "start" in got:
            got = {"all"}
        print(f"  {path}: {' '.join(sorted(got)) or 'none'}", file=sys.stderr)
        want |= got
    print("all" if "all" in want else " ".join(n for n in names if n in want) or "none")


main()
