#!/usr/bin/env python3
"""records.py HEAPPOPOTAMUS TOY [plain|loose]: the names of a Haskell record's fields, against the declarations in
toys/hs/Records.hs (each field there has a value of its own). Without names a program has none: `plain`, for one that is
stripped or of a GHC before 9.8 without DuplicateRecordFields, wants every field without one. `loose`: one built with -O0. Prints what is wrong; exits 1 if anything is."""
import subprocess, sys

hp, toy = sys.argv[1:3]
way = sys.argv[3] if len(sys.argv) > 3 else "fld"
wrong = []
N = 1000


def s(i):
    return f'"s{N + i}"'


# what each constructor's fields are, as they lie in memory: pointers first, then the words. "" has no name, and that is right
records = {
    "Plain": [("pName", s(2)), ("pFlag", "True"), ("pLazy", N + 5), ("pAge", N + 1), ("pRatio", N + 0.5), ("pWord", N + 4), ("pChar", "'q'")],
    "Refs": [("rTVar", "TVar"), ("rIORef", "IORef, STRef (MutVar)"), ("rMVar", "MVar"), ("rMaybe", f"Just {N + 4}"), ("rNumber", N + 9)],
    "Newtypes": [("nName", s(2)), ("nCount", N + 1)],
    "Line": [("label", s(5)), ("from.px", N + 1), ("from.py", N + 2), ("to.px", N + 3), ("to.py", N + 4)],
    "Tour": [("first.label", s(5)), ("first.from.px", N + 1), ("first.from.py", N + 2), ("first.to.px", N + 3), ("first.to.py", N + 4), ("stops", N + 6)],
    "Pairs": [("created.1", N + 1), ("created.2", N + 2), ("other", N + 3)],
    "Mixed": [("mLoose", s(2)), ("mLoose", N + 1), ("mLast", N + 3)],
    "Small": [("sText", s(5)), ("s8", -8), ("s16", N + 16), ("s32", -32), ("sFloat", N + 0.25), ("sW8", 200)],
    "Painted": [("colour.1", 1), ("colour.2", 2), ("colour.3", 3), ("thick", N + 4)],
    "Circle": [("tag", s(2)), ("radius", N + 0.5)],
    "Square": [("tag", s(1)), ("corner", s(2)), ("side", N + 0.75), ("extra", N + 4)],
    "Nowhere": [("reason", s(1))],
    "M1": [("m", N + 1)],
    "M2": [("k", s(1)), ("m", N + 2)],
    "M6": [("k", s(1))],
    "M7": [("z", N + 1), ("m", N + 2)],
    "M8": [("k", s(2)), ("m", N + 1)],
    "M9": [("z", N + 1)],
    # GHC keeps which of the two it is, and the number: neither is the field
    "Sum": [("", None), ("", N), ("sumLast", N + 2)],  # (GHC 9.4 leaves it as it is: a field, `sumOf`)
    "FI": [("fiA", N + 1), ("fiB", N + 2)],
    "FB": [("fbA", N + 1), ("fbB", N + 2)],
    # a GADT's: which constructor a selector is for isn't said by it
    "GI": [("", s(2)), ("", N + 1)],
    "GB": [("", s(2)), ("", N + 1)],
    "HI": [("", s(2)), ("", N + 1)],
    "HB": [("", s(2)), ("", N + 1)],
    ":+:": [("left", N + 1), ("+++", N + 2), ("größe'", N + 3), ("_under", N + 4)],
    "Param": [("pa", s(1)), ("pb", f"Just {s(2)}")],
    # (Typeable keeps nothing of such a type, so among GADTs it isn't sure either)
    "Rank": [("", "a function"), ("", N + 1)],
    "Unexported.Classy": [("hShow", "a function"), ("hBoth", "a function"), ("hPlain", N + 1)],
    "Unexported.Ranked": [("hPoly", "a function"), ("hAfter", N + 1)],
    "Positional": [("", s(2)), ("", N + 1)],
    "Unexported.Hidden": [("hText", s(2)), ("hInt", N + 1), ("hRatio", N + 0.125)],
}
for con, want in records.items():
    out = subprocess.run([hp, "index", "--after", "700", "--values", con if "." in con else f"Main.{con}", toy], capture_output=True, text=True, errors="replace").stdout
    got = [f.split("\t")[1:3] for f in out.split("\n") if f.startswith("field\t")]
    if way == "plain":
        if not got or any(name for name, _ in got):
            wrong.append(f"{con}: names where there can be none, {got}")
        continue
    if way == "loose":
        # not optimized: nothing is unpacked, so the fields are in the source's order and each is whole
        flat = {name: value for name, value in want if name and "." not in name and con != "Mixed"}
        lazy = ("pLazy", "rTVar", "rIORef", "rMVar", "rMaybe", "pb")
        bad = [name for name, value in flat.items() if name not in lazy and [name, str(value)] not in got]
        if bad or not all(name for name, _ in got if want[0][0] or con == "Sum"):
            wrong.append(f"{con}: {bad} of {got}")
        continue
    if con == "Sum" and got[:1] == [["sumOf", f"L {N}"]]:
        got[:1] = [["", None], ["", str(N)]]
    ok = len(got) == len(want) and all(g[0] == name and (value is None or g[1] == str(value)) for g, (name, value) in zip(got, want))
    if not ok:
        wrong.append(f"{con}: {got}, not {want}")
print("\n".join(wrong[:12]), end="")
sys.exit(1 if wrong else 0)
