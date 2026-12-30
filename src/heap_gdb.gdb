# What gdb does first when it gets the program from the map (heap_gdb.c gives it this file, and the values in its environment: the
# thread that the program was halted in, 0: none; the block, 0: none; its type as the program calls it, empty: not known).
# It goes to the call that did it, out of the tap and out of what has no source here, and gives $block its type.
python
import os, re

def heappopotamus_whole_name(name):
    """with what it is declared in (`shop::Order<long>`), if only one type is called so: the map leaves that out. Some compilers write
    `Order<long int>`, which gdb lists as `Order<long>`: so gdb is asked for the name in each place that has an Order"""
    plain = name.split("<")[0]
    listed = gdb.execute("info types -q " + re.sub(r"[^A-Za-z0-9_]", ".", plain), to_string=True)
    lines = [l.split(":", 1)[1].strip().rstrip(";") for l in listed.splitlines() if re.match(r"\d+:", l)]
    places = {l[:at.start()] for l in lines for at in re.finditer("::" + re.escape(plain) + "(?=<|$)", l)}
    found = set()
    for place in places:
        try:
            found.add(str(gdb.lookup_type(place + "::" + name)))
        except (gdb.error, RuntimeError):
            pass
    return found.pop() if len(found) == 1 else name

def heappopotamus_arrive(tid, addr, name):
    for thread in gdb.selected_inferior().threads():
        if tid and thread.ptid[1] == tid:
            thread.switch()
    calls, frame = [], gdb.newest_frame()
    while frame and len(calls) < 24:
        calls.append(frame)
        frame = frame.older()
    tap = [i for i, f in enumerate(calls) if "libheappopotamus" in (gdb.solib_name(f.pc()) or "")]
    if tap:
        above = calls[tap[-1] + 1:]
        with_line = [f for f in above if f.find_sal().symtab]
        with_source = [f for f in with_line if os.path.exists(f.find_sal().symtab.fullname())]
        for f in (with_source or with_line or above)[:1]:
            f.select()
    for called in (str, "struct {}".format, heappopotamus_whole_name) if addr and name else ():
        try:
            its = gdb.lookup_type(called(name)).pointer()
        except (gdb.error, RuntimeError):
            continue
        gdb.set_convenience_variable("block", gdb.Value(addr).cast(its))
        break
    gdb.execute("frame")
    block = gdb.convenience_variable("block")
    if block is not None:
        gdb.write("$block = (%s) %#x\n" % (block.type, addr))

heappopotamus_arrive(int(os.environ.pop("HEAPPOPOTAMUS_THREAD", "0")), int(os.environ.pop("HEAPPOPOTAMUS_BLOCK", "0"), 16),
                     os.environ.pop("HEAPPOPOTAMUS_TYPE", ""))
del heappopotamus_arrive, heappopotamus_whole_name
end
