# Allocators

How heappopotamus knows an allocator other than glibc's malloc: a spec
file each. These are built in; files of yours in
`~/.config/heappopotamus/allocators/*.spec` are read after them (one with
the same `allocator` name takes its place).

A line is a word and what it says; `#` starts a comment.

```
allocator NAME            its name, short: what the map and the logs call it
title TEXT                its region's name on the map (default: NAME)
detect SYMBOL...          it is there when any of these functions is in the
                          program or a library it loads; or a section of
                          that name (`.go.buildinfo`), as a program without
                          symbols still has
runtime module GLOB...    frames in these files are the allocator's, not the
                          call site (`*` matches any run of characters)
runtime function GLOB...  so are frames in functions with these names, as
                          written or as read (`_ZN2os6malloc*`, `alloc::*`)
over another              what it gives out another allocator gave it (malloc, or
                          whichever the program chose): a chunk that both
                          report is that one's, and is on the map once
malloc SYMBOL...          with any of these functions in the same file that
                          other one is the C library's malloc: this one is not
                          probed for it, the tap sees it all
describe NAME             a runtime's plugin (NAME.so, or a path): what each chunk is,
                          what each field (python, ghc, ocaml, go, jvm,
                          dotnet, node, beam, php), for some what was there
                          before attaching
helper PROGRAM ARGS...    a program of yours that tells more (below)

alloc SYMBOL... size=V addr=V        a chunk was given out
realloc SYMBOL... old=V size=V addr=V   one moved (old freed, addr given out)
free SYMBOL... addr=V                one went back
```

A function is probed in every file that has it (the program and its
libraries). Each `SYMBOL...` is one function by its names (a library may
call it `malloc`, `je_malloc` or `_rjem_malloc`); they are probed alike,
and two names of one address are one probe. A name starting with `*`
matches every function whose name ends so (`*___rust_alloc` matches
Rust's mangled `_RNv..._7___rustc12___rust_alloc`), in `detect` too.

Values `V`:

```
argN            the Nth argument (1 to 6)
ret             what it returned (alloc, realloc: on return)
argN*argM       their product (calloc)
[argN+OFF]      the word at that address (OFF in bytes, may be 0, may be 0x..)
[ret+OFF]:4     4 bytes there (1, 2, 4 or 8)
V<<N            shifted left (blocks to bytes)
```

An allocation's values are worked out when it returns, from the arguments
it was called with and what it returned; a free's when it is called,
before the memory goes back.

Probes are eBPF uprobes: a program using one of these allocators is
started with them instead of the tap (`just caps` first), and a running
one attached to as any other.

## Helpers

A helper is a program heappopotamus runs (without its privileges) with
the pid as its last argument, every few seconds while the map is open. It
reads what it likes (`/proc/PID/mem` and `process_vm_readv` work for the
user who started the program) and prints a line for each thing it knows:

```
region LO HI NAME         a range of memory and what it is (hex addresses)
chunk ADDR SIZE NAME      a chunk, and what it is: one not seen allocated is
                          put on the map; one already there gets the name
stat GROUP NAME VALUE [FILL] [PLACE] [TIP]
                          a row for lopan's stats panel, fields separated by
                          tabs (lopan's docs/remote.md has the widths)
```

A helper named without a path is one of heappopotamus's own: `helpers/`
in the source, `libexec/heappopotamus/` installed (`helpers/jvm` asks the
JVM with its own `jcmd`). Its first run is waited for, a moment, before
the first map.
