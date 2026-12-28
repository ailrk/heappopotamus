#!/usr/bin/env python3
"""c_random.py HEAPPOPOTAMUS FOLDER FIRST-LAST [CC OPTS]: random C programs with random structs, each writing down its own truth (every object's address, type,
fields, and what points to it), against `index --types` and `--values`. "not known" is no fault; a wrong type, value, target or holder is. FOLDER: for the programs. Prints the faults; exits 1
if there are any, or if nothing was compared."""
import collections, os, random, subprocess, sys
hp, d, seeds = sys.argv[1:4]; cc = sys.argv[4:] or ["gcc", "-O2"]
a, b = map(int, (seeds + "-" + seeds).split("-")[:2])
SCAL = {"int": ("%d", lambda r: r.randint(-10**9, 10**9)), "unsigned": ("%u", lambda r: r.randint(0, 2**32 - 1)), "short": ("%d", lambda r: r.randint(-30000, 30000)),
        "long": ("%ld", lambda r: r.randint(-2**62, 2**62)), "unsigned long": ("%lu", lambda r: r.randint(0, 2**64 - 1)), "unsigned short": ("%u", lambda r: r.randint(0, 65535)),
        "double": ("%.1f", lambda r: r.randint(-4000, 4000) / 2), "float": ("%.1f", lambda r: r.randint(-4000, 4000) / 2), "_Bool": ("b", lambda r: r.randint(0, 1))}
allfaults = 0; totals = collections.Counter()
for seed in range(a, b + 1):
    r = random.Random(seed); n = r.randint(4, 12); S = []
    for i in range(n):
        f = []
        for k in range(r.randint(1, 7)):
            kind = r.choice(["scal"] * 4 + ["text", "str", "ptr", "ptr", "void", "arr", "emb", "uni", "ptrs"])
            if kind == "scal": f.append((f"s{k}", kind, r.choice(list(SCAL))))
            elif kind == "text": f.append((f"t{k}", kind, r.randint(4, 24)))
            elif kind in ("str", "void"): f.append((f"{kind[0]}{k}", kind, None))
            elif kind == "ptr": f.append((f"p{k}", kind, r.randrange(n)))
            elif kind == "ptrs": f.append((f"q{k}", kind, (r.randrange(n), r.randint(2, 4))))
            elif kind == "arr": f.append((f"a{k}", kind, (r.choice(["int", "short", "double"]), r.randint(2, 4))))
            elif kind == "emb" and i: f.append((f"e{k}", kind, r.randrange(i)))
            elif kind == "uni": f.append((f"u{k}", kind, (r.randrange(n), r.randrange(n))))
        f.insert(r.randint(0, len(f)), ("id", "scal", "long"))
        S.append(f)
    flex = {i for i in range(n) if r.random() < .15}
    how = [r.choice(["own", "own", "main", "hand", "array", "grow", "header"]) if i not in flex else r.choice(["own", "main"]) for i in range(n)]
    held = [r.choice(["table", "table", "list", "void", "none"]) for i in range(n)]
    N = [r.randint(2, 30) for _ in range(n)]
    src = ["#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <unistd.h>\n#define NI __attribute__((noinline))",
           "NI static void *xmalloc(size_t n){void*p=calloc(1,n);if(!p)abort();return p;}", "NI static void *hand(int k,size_t n){(void)k;return xmalloc(n);}",
           "NI static void *behind(size_t n){size_t*p=xmalloc(n+16);*p=n;return p+2;}", "NI static char *text(long i){char b[40];snprintf(b,40,\"text %ld\",i);return strcpy(xmalloc(strlen(b)+1),b);}", "static FILE *T;"]
    src += [f"typedef struct S{i} S{i};" for i in range(n)]
    def member(name, kind, x):
        return {"scal": lambda: f"{x} {name};", "text": lambda: f"char {name}[{x}];", "str": lambda: f"char *{name};", "void": lambda: f"void *{name};", "ptr": lambda: f"S{x} *{name};",
                "ptrs": lambda: f"S{x[0]} *{name}[{x[1]}];", "arr": lambda: f"{x[0]} {name}[{x[1]}];", "emb": lambda: f"S{x} {name};", "uni": lambda: f"union {{ S{x[0]} *l; S{x[1]} *r; }} {name};"}[kind]()
    flexin = lambda i: i in flex
    for i, f in enumerate(S):
        f[:] = [m for m in f if not (m[1] == "emb" and m[2] in flex)]
        src.append(f"struct S{i} {{ " + " ".join(member(*m) for m in f) + (" int tail[];" if i in flex else "") + " };")
    src += [f"S{i} *all{i}[{N[i]}]; void *some{i}[{N[i]}];" if False else f"static S{i} *o{i}[{N[i]}];" for i in range(n)]
    # the truth is kept in tables that debug info doesn't know: numbers, turned round
    src.append("static unsigned long hide(void*p){return ~(unsigned long)p;}")
    src = [s for s in src if not s.startswith("static S")]
    src += [f"static unsigned long h{i}[{N[i]}];\n#define O{i}(k) ((S{i}*)~h{i}[k])" for i in range(n)]
    roots = [f"S{i} *g{i}[{N[i]}];" if held[i] == "table" else f"void *v{i}[{N[i]}];" if held[i] == "void" else f"S{i} *l{i};" if held[i] == "list" else "" for i in range(n)]
    src += roots
    vals = {}
    def fill(i, k, path, sid, depth=0):
        out = []
        for name, kind, x in S[i]:
            p, q = path + name, sid + "." + name
            if name == "id": v = len(vals) + 1000 * (seed % 1000) + 7; vals[p, i, k, depth] = v; out.append(f'{p}={v}L; fprintf(T,"f %s {{}}\\n","{v}");'.replace("{}", "")); out[-1] = f'{p}={v}L; F("{q}","%ld",{p});'
            elif kind == "scal":
                fmt, g = SCAL[x]; v = g(r); lit = f"{v}UL" if x == "unsigned long" else f"{v}L" if x == "long" else str(v)
                out.append(f'{p}=({x})({lit}); F("{q}","{fmt if fmt != "b" else "%s"}",{p if fmt != "b" else p + "?" + chr(34) + "true" + chr(34) + ":" + chr(34) + "false" + chr(34)});')
            elif kind == "text": s = "".join(r.choice("abc XYZ019") for _ in range(r.randint(0, x - 1))); out.append(f'strcpy({p},"{s}"); F("{q}","\\"%s\\"",{p});')
            elif kind == "str": out.append(f'{p}=text({r.randint(0, 9999)}); F("{q}","\\"%s\\"",{p});' if r.random() < .8 else f'F("{q}","NULL%s","");')
            elif kind == "ptr": out.append(ref(p, q, x))
            elif kind == "ptrs":
                for z in range(x[1]): out.append(ref(f"{p}[{z}]", f"{q}[{z}]", x[0]))
            elif kind == "void": out.append(ref(p, q, r.randrange(n)))
            elif kind == "uni":
                side = r.randint(0, 1); out.append(ref(f"{p}.{'lr'[side]}", f"{q}.l", x[side], union=True))
            elif kind == "arr":
                for z in range(x[1]):
                    fmt, g = SCAL[x[0]]; out.append(f'{p}[{z}]={g(r)}; F("{q}[{z}]","{fmt}",{p}[{z}]);')
            elif kind == "emb": out += fill(x, k, p + ".", q, depth + 1)
        return out
    def ref(p, q, t, union=False):
        if r.random() < .25: return f'F("{q}","NULL%s","");'
        z = r.randrange(N[t]); return f'{p}=O{t}({z}); fprintf(T,"p\\t%s\\t{t}\\t%lx\\t%lx\\n","{q[1:]}",(unsigned long)O{t}({z}),(unsigned long)&{p});'
    src.append('#define F(q,f,...) fprintf(T,"f\\t%s\\t" f "\\n",&(q)[1],__VA_ARGS__)')
    main = ['int main(int c,char**v){(void)c;T=fopen(v[1],"w");']
    for i in range(n):
        size = f"sizeof(S{i})" + (f"+{r.choice([3, 5, 8])}*sizeof(int)" if i in flex else "")
        if how[i] == "own": src.append(f"NI static S{i} *S{i}_new(void){{S{i} *it=xmalloc({size});return it;}}"); make = f"S{i}_new()"
        elif how[i] == "main": make = f"xmalloc({size})"
        elif how[i] == "hand": make = f"hand({i},{size})"
        elif how[i] == "header": make = f"behind({size})"
        if how[i] in ("array", "grow"):
            main.append(f"{{S{i} *m={'xmalloc(' if how[i] == 'array' else 'realloc(realloc(0,16),'}{N[i]}*sizeof(S{i}));memset(m,0,{N[i]}*sizeof(S{i}));for(int k=0;k<{N[i]};k++)h{i}[k]=hide(m+k);}}")
        else: main.append(f"for(int k=0;k<{N[i]};k++){{void *m={make};h{i}[k]=hide(m);}}")
    for i in range(n):
        body = []
        for k in range(N[i]):
            body.append(f'fprintf(T,"o\\t{i}\\t%lx\\t%zu\\n",(unsigned long)O{i}({k}),sizeof(S{i}));' + "".join(fill(i, k, f"O{i}({k})->", "")))
            root = {"table": f"g{i}[{k}]=O{i}({k});", "void": f"v{i}[{k}]=O{i}({k});", "list": f"l{i}=O{i}({k});", "none": ""}[held[i]]
            body.append(root)
        src.append(f"NI static void fill{i}(void){{" + "\n".join(body) + "}")
        main.append(f"fill{i}();")
    main.append("long sum=0;" + "".join(f"for(int k=0;k<{N[i]};k++)sum+=(long)"+{"table":f"g{i}[k]->id","void":f"v{i}[k]"}[held[i]]+";" for i in range(n) if held[i] in ("table","void"))+"".join(f"sum+=l{i}->id;" for i in range(n) if held[i]=="list")+"fprintf(T,\"\\n\",sum);"); main.append('fprintf(T,"end\\n");fclose(T);for(;;)sleep(1);}')
    src.append("\n".join(main))
    os.makedirs(d, exist_ok=True); open(f"{d}/{seed}.c", "w").write("\n".join(src))
    c = subprocess.run([*cc, "-g", "-w", "-std=gnu11", f"{d}/{seed}.c", "-o", f"{d}/{seed}"], capture_output=True, text=True)
    if c.returncode: print(seed, "doesn't build", c.stderr[:300]); continue
    def index(*what):
        return [l.split("\t") for l in subprocess.run([hp, "index", "--after", "600", *what, f"{d}/{seed}", f"{d}/{seed}.truth"], capture_output=True, text=True, errors="replace", timeout=60).stdout.split("\n")]
    types = index("--types"); objs, cur = {}, None; faults = []
    for l in open(f"{d}/{seed}.truth"):
        w = l.rstrip("\n").split("\t")
        if w[0] == "o": cur = objs[int(w[2], 16)] = dict(t=int(w[1]), f={}, p={}, size=int(w[3]))
        elif w[0] == "f": cur["f"][w[1]] = w[2]
        elif w[0] == "p": cur["p"][w[1]] = (int(w[2]), int(w[3], 16)); cur["f"][w[1]] = None
    byid = {(o["t"], o["f"].get("id")): (ad, o) for ad, o in objs.items()}
    first = {i: {m[2] for m in S[i][:1] if m[1] == "emb"} for i in range(n)}
    def begins(i):
        s = {i}
        while first[i]: i = next(iter(first[i])); s.add(i)
        return s
    count = {f[8]: int(f[3]) for f in types if f[0] == "type"}
    for i in range(n):
        got = count.get(f"S{i}", 0); totals["objects"] += N[i]; totals["known"] += got
        if got > N[i]: faults.append(f"S{i} ({how[i]}, {held[i]}): {got}, truly {N[i]}")
    for i in range(n):
        if not count.get(f"S{i}"): continue
        rows = []; heldby = []; sides = {}
        for f in index("--values", f"S{i}"):
            if f[0] == "value": rows.append((f, {}, {}, []))
            elif f[0] == "field":
                if f[1].endswith((".l", ".r")):  # (the member that is meant is shown, the truth says .l for both; its type is compared below)
                    sides.setdefault(len(rows) - 1, {})[f[1][:-1] + "l"] = f[1][-1]; f[1] = f[1][:-1] + "l"
                rows[-1][1][f[1]] = f[2]; rows[-1][2][f[1]] = f[4]
            elif f[0] == "holders": rows[-1][3].append(int(f[1]))
            elif f[0] in ("again", "marked") and f[1] != "1": faults.append(f"S{i}: not found {f[0]}")
            elif f[0] == "held-by": heldby.append(f)
        for x, (v, fields, to, h) in enumerate(rows):
            ad, true = byid.get((i, fields.get("id")), (0, None))
            if not true: faults.append(f"S{i} ({how[i]}, {held[i]}): a row that is none: {dict(list(fields.items())[:5])}"); continue
            totals["rows"] += 1
            for name, want in true["f"].items():
                totals["fields"] += 1
                if name not in fields: faults.append(f"S{i}.{name}: not there"); continue
                if want is not None and want != fields[name] and not (want.startswith('"') and to.get(name)): faults.append(f"S{i}.{name}: {fields[name]!r}, truly {want!r}")
                if want is None:
                    t = to[name].split("/")[0]
                    if t and name.endswith(".l"):
                        at, path = i, name.split(".")
                        for part in path[:-2]: at = next(m[2] for m in S[at] if m[0] == part)
                        lr = next(m[2] for m in S[at] if m[0] == path[-2]); side = sides.get(x, {}).get(name); totals["union sides"] += 1
                        if side and lr["lr".index(side)] != true["p"][name][0]: faults.append(f"S{i}.{name}: shown as .{side}, S{lr['lr'.index(side)]}, truly S{true['p'][name][0]}")
                    totals["pointers"] += 1; totals["targets known"] += t != ""
                    if t and t != f"S{true['p'][name][0]}" and not (t.startswith("begins with S") and int(t[13:]) in begins(true["p"][name][0])): faults.append(f"S{i}.{name}: leads to {to[name]}, truly S{true['p'][name][0]}")
            for name in fields:
                if name not in true["f"] and name != "tail": faults.append(f"S{i}.{name}: there is none")
            if x == 0:
                by = {(o["t"], hd) for hd, o in objs.items() for (t, at) in o["p"].values() if at == ad}
                for f in heldby:
                    t = f[2].split("/")[0]; totals["holders"] += 1
                    if t.startswith("S") and int(t[1:]) not in {q for q, _ in by}: faults.append(f"S{i}: held by {f[1:4]}, truly by {sorted({q for q, _ in by})}")
                    if not t and f[1] not in (f"the variable g{i}", f"the variable l{i}", f"the variable v{i}"): faults.append(f"S{i}: held by {f[1]!r}")
                if held[i] in ("table", "void", "list"): pass
                known = [f for f in heldby if f[2].startswith("S")]
                if len(heldby) < 20 and len(known) > len(by): faults.append(f"S{i}: {len(known)} holders, truly {len(by)}")
                totals["holders true"] += len(by); 
    if faults: allfaults += len(faults); print(f"seed {seed}: {len(faults)}"); print("   " + "\n   ".join(list(dict.fromkeys(x for x in faults if "variable m in main" not in x))[:9]))
if allfaults or totals["rows"] < 20 or totals["known"] * 5 < totals["objects"]:
    print(dict(totals), "faults", allfaults)
    sys.exit(1)
