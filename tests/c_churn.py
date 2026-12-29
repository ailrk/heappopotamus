#!/usr/bin/env python3
"""c_churn.py HEAPPOPOTAMUS TOYS CC DIR: the map by type of a C program that makes and frees all the time (toys/churn.c), from slow
to faster than one can read: at every look but the first as many of each type as there are, or fewer where it can't be known,
but never more. Beside a row its panel is of the same object, or says that it is gone, and never shows another. Prints what was
wrong; exits 1 if anything was."""
import os, re, subprocess, sys, time

hp, toys, cc, folder = sys.argv[1:5]
T, NL = "\t", "\n"
wrong = []
os.makedirs(folder, exist_ok=True)
program = os.path.join(folder, "churn")
subprocess.run([cc, "-std=gnu11", "-w", "-O1", "-g", os.path.join(toys, "churn.c"), "-o", program], check=True, stderr=subprocess.DEVNULL)

def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)

for rate in ("1", "20", "100", "1000"):
    p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)

    def ask(word, body=""):
        b = body.encode()
        p.stdin.write(f"{word}\t{len(b)}\n".encode() + b)
        p.stdin.flush()
        head = p.stdout.readline().decode().rstrip(NL)
        return p.stdout.read(int(head.split(T)[1])).decode(errors="replace")

    def text(*asked):
        f = ask("files", T.join(asked)).rstrip(NL).split(T)
        return (unescape(f[2]), unescape(f[3])) if len(f) > 3 else ("", "")

    def look():
        time.sleep(1.1)
        ask("refresh", NL + T.join(["0", "0", "30000", "30000", "0.1", "", "150"])) # (from afar: near a type each object has a box, and that takes longer)
        rows = [l.split(T) for l in ask("index-delta", "0").split(NL)]
        return {r[1]: r[7] for r in rows if r[0] == "n" and r[1].startswith("type/")}

    ask("open", T.join([program, "type", rate]))
    first = look()
    many = {"Order": 800, "Line": 2400, "Customer": 200, "Shop": 1}
    for id, said in first.items():  # (some may not be known yet, but none may be wrong)
        name = id.split("/")[1]
        if name in many and int(re.search(r"x([\d,]+)", said).group(1).replace(",", "")) > many[name] * 1.02:
            wrong.append(f"{rate}/ms, the first look: {said}")
    for turn in range(4):
        types = look()
        for name, many in (("Order", 800), ("Line", 2400), ("Customer", 200), ("Shop", 1)):
            is_ = [re.search(r"x([\d,]+)", said) for id, said in types.items() if id.startswith(f"type/{name}/") and not id.endswith("+")]  # (+: `begins with` it)
            count = int(is_[0].group(1).replace(",", "")) if is_ and is_[0] else 0
            # (At the moment of a look one may be between its making and its freeing. And two lines are just as big as a text:
            # each stands where the other stood, and at such a speed nobody can say which was read. Then they are not known)
            least = 2000 if name == "Line" and int(rate) >= 100 else many - many // 50
            if not least <= count <= many + many // 50:
                wrong.append(f"{rate}/ms: {name} x{count}, truly {many}")
        order = next((id for id in types if id.startswith("type/Order/") and not id.endswith("+")), None)
        if not order:
            continue
        table, spans = text(order, "1", "values")
        lines, seen, told = table.split(NL), 0, 0
        for span in (l.split(T) for l in spans.split(NL)):
            key = next((x for x in span if x.startswith("f0@")), None)
            row = re.match(r"\S+\s+(\d+)", lines[int(span[0]) - 1]) if key else None
            if not row:
                continue
            seen += 1
            if seen % 9 == 0:
                panel = text(order, "1", "values", "panel", key)[0]
                shown = re.search(r"^\s*number\s+\S+\s+\d+\s+\S.*?\s+(\d+)$", panel, re.M)
                told += shown is not None or "gone: the program freed it" in panel
                if shown and shown.group(1) != row.group(1):
                    wrong.append(f"{rate}/ms: beside order {row.group(1)} the panel shows {shown.group(1)}, and doesn't say so")
        # (a row whose order was freed since the look says so, and on a slow machine that may be all of them: then each does, or
        # the page says that none is left. And beside a row there is its panel, or that it is gone)
        gone = table.count("gone: the program freed it") or table.startswith("None of these is found now")
        if (not seen and not gone) or (rate == "1" and seen >= 9 and not told):
            wrong.append(f"{rate}/ms: a page of {seen} orders, {told} panels")
    p.stdin.close()
    p.wait()
print("; ".join(dict.fromkeys(wrong)), end="")
sys.exit(1 if wrong else 0)
