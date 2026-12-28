#!/usr/bin/env python3
"""c_churn.py HEAPPOPOTAMUS TOYS CC DIR: the map by type of a C program that makes and frees all the time (toys/churn.c), slow
and fast: at every look as many of each type as there are; a row's text is its own; and beside a row its panel is of the
same object, or says that it is gone, but never shows another. Prints what was wrong; exits 1 if anything was."""
import os, re, subprocess, sys, time

hp, toys, cc, folder = sys.argv[1:5]
T, NL = "\t", "\n"
wrong = []
os.makedirs(folder, exist_ok=True)
program = os.path.join(folder, "churn")
subprocess.run([cc, "-std=gnu11", "-w", "-O1", "-g", os.path.join(toys, "churn.c"), "-o", program], check=True, stderr=subprocess.DEVNULL)

def unescape(s):
    return re.sub(r"\\(.)", lambda m: {"n": NL, "t": T}.get(m.group(1), m.group(1)), s)

for rate in ("1", "20"):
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
        ask("refresh", NL + T.join(["0", "0", "30000", "30000", "20", "", "150"]))
        rows = [l.split(T) for l in ask("index-delta", "0").split(NL)]
        return {r[1]: r[7] for r in rows if r[0] == "n" and r[1].startswith("type/")}

    ask("open", T.join([program, "type", rate]))
    look()
    for turn in range(4):
        types = look()
        for name, many in (("Order", 800), ("Line", 2400), ("Customer", 200), ("Shop", 1)):
            is_ = [re.search(r"x([\d,]+)", said) for id, said in types.items() if id.startswith(f"type/{name}/")]
            count = int(is_[0].group(1).replace(",", "")) if is_ and is_[0] else 0
            # (at the moment of a look one may be between its making and its freeing)
            if abs(count - many) > many // 50:
                wrong.append(f"{rate}/ms: {name} x{count}, truly {many}")
        order = next((id for id in types if id.startswith("type/Order/") and not id.endswith("+")), None)
        if not order:
            continue
        table, spans = text(order, "1", "values")
        lines, seen = table.split(NL), 0
        for span in (l.split(T) for l in spans.split(NL)):
            key = next((x for x in span if x.startswith("o@")), None)
            row = re.match(r"\s*[\d,]+\s+(\d+)\s", lines[int(span[0]) - 1]) if key and span[0].isdigit() and int(span[0]) <= len(lines) else None
            if not row:
                continue
            note = re.search(r"order (\d+)", lines[int(span[0]) - 1])
            if note and note.group(1) != row.group(1):
                wrong.append(f"{rate}/ms: the row of order {row.group(1)} has the text of {note.group(1)}")
            seen += 1
            if seen % 9 == 0:
                shown = re.search(r"^\s*number\s+\S+\s+\d+\s+\S+\s+(\d+)", text(order, "1", "values", "panel", key)[0], re.M)
                if shown and shown.group(1) != row.group(1):
                    wrong.append(f"{rate}/ms: beside order {row.group(1)} the panel shows {shown.group(1)}, and doesn't say so")
        if rate == "1" and not seen:
            wrong.append("1/ms: a page of orders without a row")
    p.stdin.close()
    p.wait()
print("; ".join(dict.fromkeys(wrong)), end="")
sys.exit(1 if wrong else 0)
