# What gdb does first when it gets the program from the map (heap_gdb.c gives it this file, and the values in its environment: the
# thread that the program was halted in, 0: none; the block, 0: none; its type as the program calls it, empty: not known).
# It goes to the call that did it, out of the tap and out of what has no source here, and gives $block its type. That call is only looked at:
# the thread is in the tap still, and leaves it when the user first steps (going out of a `free` frees, so not before that is asked for).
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

def heappopotamus_calls():
    """the calls the thread is in, the innermost first, and which of them is the program's own that led into the tap (None: it isn't in it)"""
    calls, frame = [], gdb.newest_frame()
    while frame and len(calls) < 24:
        calls.append(frame)
        frame = frame.older()
    tap = [i for i, f in enumerate(calls) if "libheappopotamus" in (gdb.solib_name(f.pc()) or "")]
    above = range(tap[-1] + 1, len(calls)) if tap else ()
    with_line = [i for i in above if calls[i].find_sal().symtab]
    with_source = [i for i in with_line if os.path.exists(calls[i].find_sal().symtab.fullname())]
    return calls, next(iter(with_source or with_line or above), None)

class HeappopotamusReturn(gdb.Breakpoint):
    """where this thread comes back to `frame`: nothing is said of it (`finish` would say where, and what was returned)"""
    def __init__(self, frame):
        super().__init__("*%#x" % frame.pc(), internal=True)
        self.silent, self.thread, self.frame = True, gdb.selected_thread().num, frame
    def stop(self):
        at = gdb.newest_frame()
        while at and at.type() == gdb.INLINE_FRAME:
            at = at.older()
        return at == self.frame

def heappopotamus_runs(command, until=None):
    """is it stopped by that, and by nothing else? What gdb says of another stop, it has said, or `said` has it"""
    stops = []
    gdb.events.stop.connect(stops.append)
    try:
        said = gdb.execute(command, to_string=True)
    finally:
        gdb.events.stop.disconnect(stops.append)
    met = stops and (stops[-1].breakpoints == [until] if isinstance(stops[-1], gdb.BreakpointEvent) else type(stops[-1]) is gdb.StopEvent and not until)
    if not met:
        gdb.write(said.replace("Continuing.\n", "", 1))
    return met

def heappopotamus_inlined(frame):
    """out of what is inlined there, a library's most likely"""
    quiet = "suppress-cli-notifications" # (gdb 14 on: before, it says where that is)
    try:
        before = gdb.parameter(quiet)
        gdb.execute("set %s on" % quiet)
    except (gdb.error, RuntimeError):
        quiet = ""
    try:
        frame.select()
        met = heappopotamus_runs("finish")
    finally:
        if quiet:
            gdb.execute("set %s %s" % (quiet, "on" if before else "off"))
    if quiet and not met and gdb.selected_thread():
        gdb.execute("info program")
        gdb.execute("frame")
    return met

def heappopotamus_plain_error():
    """the next error is no error, but the line it is at: without the sign that gdb 17 puts before one"""
    try:
        before = gdb.parameter("style error-prefix")
        gdb.execute("set style error-prefix")
    except (gdb.error, RuntimeError, UnicodeError): # (the sign is no ASCII: where that is all there is, gdb doesn't print it)
        return
    def again():
        gdb.events.before_prompt.disconnect(again)
        gdb.execute("set style error-prefix " + before)
    gdb.events.before_prompt.connect(again)

def heappopotamus_out():
    """before a step: out of the tap, to where the program's own lines go on. An error, which is all that keeps the user's command from
    being run: that was the step already, or something else stopped it on the way"""
    if not gdb.selected_thread() or not gdb.selected_thread().is_stopped():
        return
    calls, own = heappopotamus_calls()
    if own is None or any(f.type() == gdb.SIGTRAMP_FRAME for f in calls[:own]): # (a signal's handler, come in between, is the program's)
        return
    line = calls[own].find_sal().line
    back = next((f for f in calls[own:] if f.type() not in (gdb.INLINE_FRAME, gdb.TAILCALL_FRAME)), None)
    if not back:
        return
    there = HeappopotamusReturn(back)
    try:
        if not heappopotamus_runs("continue", there):
            raise gdb.GdbError("(it was stopped before it could step)")
    finally:
        there.delete()
    inner = gdb.newest_frame()
    while inner and inner != calls[own] and inner.type() == gdb.INLINE_FRAME:
        if inner.older() == calls[own]:
            if not heappopotamus_inlined(inner):
                raise gdb.GdbError("(it was stopped before it could step)")
            break
        inner = inner.older()
    # (what malloc gave may be all that was left of its line)
    now = gdb.newest_frame()
    sal = now.find_sal()
    if now != calls[own] or sal.line == line or sal.pc != now.pc():
        return
    heappopotamus_plain_error()
    raise gdb.GdbError(gdb.execute("frame", to_string=True).split("\n", 1)[1].rstrip() or "%d" % sal.line)

def heappopotamus_steps():
    """`next`, `step` and `until` go out of the tap first, and `step` doesn't go into its malloc. A hook of the user's own stays"""
    for command in ("next", "step", "until"):
        try:
            gdb.execute("show user hook-" + command, to_string=True)
        except gdb.error:
            gdb.execute("define hook-%s\npython heappopotamus_out()\nend" % command, to_string=True)
    for its in gdb.objfiles():
        malloc = its.lookup_global_symbol("malloc") if "libheappopotamus" in (its.filename or "") else None
        # (by its address: the symbol's own file is, by gcc's debug info, the header that declares it)
        source = gdb.find_pc_line(int(malloc.value().address)).symtab if malloc else None
        if source:
            gdb.execute("skip file " + source.filename, to_string=True)

def heappopotamus_arrive(tid, addr, name):
    for thread in gdb.selected_inferior().threads():
        if tid and thread.ptid[1] == tid:
            thread.switch()
    calls, own = heappopotamus_calls()
    if own is not None:
        calls[own].select()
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
heappopotamus_steps()
del heappopotamus_arrive, heappopotamus_whole_name, heappopotamus_steps
end
