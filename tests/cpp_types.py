#!/usr/bin/env python3
"""cpp_types.py HEAPPOPOTAMUS SHOP...: a C++ heap by type, where the numbers are known (toys/shop.cpp, each SHOP built from it
another way). Prints what is wrong; exits 1 if anything is."""
import os, subprocess, sys

hp = sys.argv[1]
wrong = []


def asked(program, *options):
    out = subprocess.run([hp, "index", "--after", "1500", *options, program], capture_output=True, text=True, errors="replace").stdout
    return [line.split("\t") for line in out.split("\n")]


def expect(what, true, shown=""):
    if not true:
        wrong.append(f"{what}: {shown!r}")


# so many of each, and in so many chunks; a list's room that isn't used is none. (`long int` is `long`, as clang writes it)
known = {
    # by their first word: classes by themselves, by a base of theirs, by the second one
    "Dog": 100, "Bird": 50, "Parrot": 25, "Hidden": 13, "Crate<double>": 17, "Crate<long>": 19, "Both": 5, "Item": 5, "begins with Item": 4,
    # containers' nodes, by what is in them
    "std::string -> Person in a map": 300, "std::string in a set": 90 + 2, "long in a list": 90 + 3, "std::string -> int in a map": 40, "Seat * in a list": 36,
    "int -> shared_ptr<Account> in a hash map": 80, "Account in a shared_ptr": 80, "Person in a shared_ptr": 80,
    # lists by how many are in them
    "std::string": 300, "Seat": 20 + 36 + 130, "Person": 100, "Hall": 3, "Rows": 1,
}
for program in sys.argv[2:]:
    name = os.path.basename(program)
    types, shifts = {}, []
    for f in asked(program, "--types"):
        if f[0] == "type" and len(f) == 11:
            said = f[8].replace("long int", "long")
            types[said] = types.get(said, 0) + int(f[3])
            shifts += [int(f[3])] if said.endswith("::Shift") else []
    for what, count in known.items():
        expect(f"{name}: {what}", types.get(what) == count, types.get(what))
    expect(f"{name}: two classes of one name", sorted(shifts) == [7, 11], shifts)
    expect(f"{name}: no node is only what it begins with", not [t for t in types if "node_base" in t and "*" not in t], sorted(types))

    def values(kind):
        rows = []
        for f in asked(program, "--values", kind):
            if f[0] == "value":
                rows.append((f[1], {}))
            elif f[0] == "field" and rows:
                rows[-1][1][f[1]] = f[2]
        return rows

    # which of several is there, an index says; none, a flag
    said = {v for v, _ in values("variant<double, std::string, std::pair<int, int>>")}
    expect(f"{name}: a variant", {"0.0", '"shape-1"', "{2, 2}"} <= said, sorted(said)[:6])
    people = {fields.get("first"): fields for _, fields in values("std::string -> Person in a map")}
    for key, field, value in [('"key-0"', "second.nick", '"nick-0"'), ('"key-1"', "second.nick", "none"), ('"key-0"', "second.tags", "[]"),
                              ('"key-1"', "second.tags", '["tag-0"]'), ('"key-0"', "second.friend_", '{"friend-0", 0, none, ...}'),
                              ('"key-1"', "second.friend_", "null"), ('"key-1"', "second.name", '"person-with-a-long-name-1"')]:
        expect(f"{name}: {key} {field}", people.get(key, {}).get(field) == value, people.get(key, {}).get(field))
    # a container's first ones, in their order; a queue whose first were taken out; what is behind a pointer to a base class
    got = [fields for _, fields in values("Rows")] or [{}]
    for field, value in [("seats", "[{0, 1}, {1, 1}, {2, 1}, ...]"), ("queue", "[{70, 2}, {71, 2}, {72, 2}, ...]"), ("none", "{}"),
                         ("ages", '{"key-0": 0, "key-1": 1, "key-10": 10, ...}'), ("words", '{"b", "d"}'), ("two", '{7: "seven"}'), ("last", "[1, 2, 3]")]:
        expect(f"{name}: {field}", got[0].get(field) == value, got[0].get(field))
    dogs = [v for v, _ in values("Dog")]
    expect(f"{name}: a Dog", '{3, "dog-number-1-long", 1}' in dogs, dogs[:3])
    behind = [fields.get("value") for _, fields in values("unique_ptr<zoo::Animal>")]
    expect(f"{name}: behind an Animal", '{3, "dog-number-1-long", 1}' in behind, behind[:3])

print("\n".join(wrong))
sys.exit(bool(wrong))
