#!/usr/bin/env python3
"""spaces.py HEAPPOPOTAMUS PROGRAM...: C++'s and Rust's types of one name in several namespaces (toys/spaces.cpp, toys/spaces.rs, built):
each is called with its path, and its values are read by its own fields; and texts of wide letters. Prints what was wrong; exits 1 if anything was."""
import subprocess, sys

ITEMS = {"a::Item": {"{11, 1.5}"}, "b::Item": {"{2.5, 22}"}}
CPP = {"a::Item": {"{11, 1.5}", "{12, 3.5}", "{13, 5.5}", "{14, 6.5}"}, "b::Item": {"{2.5, 22}", "{4.5, 23}", "{7.5, 24}", "{8.5, 25}", "{9.5, 26}"},
       "Outer::Item": {"{9.25}"}, "a::Box": {"{{12, 3.5}, Off}"}, "b::Box": {"{{4.5, 23}, Blue}"}, "Outer": {"{{9.25}}"},
       "char32_t[]": {'"hél😀o"'}, "char16_t[]": {'"twö 😀!"'}}
RUST = {**ITEMS, "a::State": {"On(5)", "Off"}, "b::State": {"Gone(7)", "Name(u8)"}, "local1::T": {"{5}"}, "local2::T": {"{2.5}"}}
wrong = []
for program in sys.argv[2:]:
    for name, values in (RUST if program.endswith("rs") else CPP).items():
        out = subprocess.run([sys.argv[1], "index", "--after", "1000", "--values", name, program], capture_output=True, text=True, timeout=60).stdout
        said = {line.split("\t")[1] for line in out.split("\n") if line.startswith("value\t")}
        if said != values:
            wrong.append(f"{program.split('/')[-1]}: {name}: {sorted(said)}, not {sorted(values)}")
print("; ".join(wrong)[:3000], end="")
sys.exit(1 if wrong else 0)
