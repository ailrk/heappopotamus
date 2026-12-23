# heappopotamus

heappopotamus shows a program's heap as a [lopan](../lopan) map you can
pan and zoom. Zoomed out you see the program; as you zoom in, its regions
of memory open into buckets of addresses, buckets into chunks, and chunks
into their bytes. A pointer in a chunk is a link: click it and the map
goes to the chunk it points to. Select a chunk and lines show what it
points to and what points to it. While the program runs, the map follows
it: chunks come and go, and what was written lights up.

It is a lopan plugin. lopan's window talks to it the way it talks to a
project on another machine (lopan docs/remote.md), so lopan itself knows
nothing about heaps.

## Try it

```sh
nix develop            # or: direnv allow
just build             # -> dist/heappopotamus, dist/libheappopotamus.so, dist/toy
just test
```

Tell lopan how to reach it, in `~/.config/lopan/settings`:

```
remote.heap        env
remote.heap.lopan  /path/to/heappopotamus/dist/heappopotamus
```

Then:

```sh
lopan heap:/path/to/program          # start it and show its heap
lopan "heap:/path/to/program arg1"   # with arguments
just run                             # the toy, in a lopan window
```

The program's output goes to `~/.local/state/heappopotamus/NAME.log`.
When it ends it waits there (with its memory) until you close the map,
so what it leaked is still on it. Closing the map ends the program.

### A program already running

```sh
just caps                           # once after each build: lets heappopotamus attach (asks for your password)
lopan heap:1234                     # attach to process 1234
```

heappopotamus can't load its tap into a program that is already running,
so it attaches with eBPF instead: probes on the `malloc` family of the C
library the program has mapped, for that process only. Then, with the
program paused for a moment, it walks the heap for the chunks it had
before (see below); those show as `(before attach)`, with no call site.
Closing the map takes the probes out and leaves the program running.

The probes cost the program a trap into the kernel per call while they
are in. Measured on a loop that does nothing but `malloc` and `free`:
190 million pairs a second before, about 330 thousand while attached
(some 3 µs a pair, each call trapping on entry and on return), and back
to full speed the moment the map is closed. A program that allocates
now and then hardly notices; one that allocates in a tight loop runs
hundreds of times slower until the map is closed. Starting a program
yourself (`heap:./prog`) uses the tap and costs far less.

The probes are uprobe multi links, which kernels since 6.6 put in with
`CAP_BPF` and `CAP_PERFMON`. Kernels without them get perf-event
uprobes instead, which since Linux 6.16 need `CAP_SYS_ADMIN` too.

`just caps` gives heappopotamus `CAP_BPF` and `CAP_PERFMON` (for the
probes) and `CAP_SYS_PTRACE` (to read a process that isn't its child).
A build writes a new binary, so run it again after `just build`.

Without lopan, `heappopotamus index PROG` prints the map in lopan's
format:

```sh
dist/heappopotamus index --after 500 dist/toy          # by region
dist/heappopotamus index --site dist/toy               # by call site
dist/heappopotamus index --texts dist/toy | less       # and each bucket's text
dist/heappopotamus index --pid 1234                    # a running program (just caps)
```

## What the map shows

```
the program (pid 1234)  11503 chunks  560 KB
  [heap]  11002 chunks  292 KB                 a region of memory, or a call site (lopan's grain `file`)
    55555556bc00                               a bucket: a range of addresses, aligned on its size
      list_push  24 B  born 0.002s  0x55555556bfb0     a chunk: where it was allocated, its size, when, where
      +000  70 bf 56 55 55 55 00 00  e7 03 00 00 ...   its first 64 bytes
      +010 -> 0x55555556bfd0                           a pointer in it: a link to that chunk
```

- **Regions**: `[heap]` (the main arena), `arena 7f…` (a thread's
  arena), `mmapped chunks` (big ones malloc gives a mapping of their own).
- **Call sites**: the first function on the stack outside the C library,
  the C++ library and the tap. Functions are named from the ELF symbol
  tables; a program without symbols gets `toy+1234`.
- **Buckets** hold at most 32 chunks: a region's range is halved until
  each half holds no more. A bucket keeps its place and its name while
  what is around it changes.
- **Pointers**: every aligned word of a chunk (its first kilobyte) that
  falls inside a live chunk. A number that only looks like an address
  counts too, so these are marked as guesses (lopan's dotted underline).
- **Changes**: a chunk whose bytes changed since the last look, or that
  is new, is marked as changed for ten seconds (lopan's bars beside
  changed lines; hover them for what was there before).
- **Addresses** are the same on every run: the program is started without
  address randomization, as gdb does (`HEAPPOPOTAMUS_ASLR=1` keeps it).
  So a chunk's id, its place on the map and your pins hold across runs.

### What a running program had before

Events say only what happens from the moment the probes are in, so for
the chunks before that heappopotamus reads the heap as glibc's malloc
left it: each chunk starts with a header giving its size, so a heap can
be walked header to header, and a chunk is in use when the next one's
header says so. Chunks malloc keeps aside to give out again (its tcache)
still look in use; glibc marks each with the same random key, which
gives them away. glibc 2.43 and later has no fastbins; for older ones
the main arena is found by its pointer to the heap's top, and its
fastbins are taken out too. Big chunks are found by their own mappings.

`heappopotamus walkcheck PROG` tests this: it starts PROG with the tap,
walks its heap, and compares. On the toy, every one of the tap's 11,477
chunks is found, and the walk finds 7 more: what was allocated before
the tap was loaded.

## How it works

```
the program
  └─ libheappopotamus.so (LD_PRELOAD): malloc, free, realloc...  ──▶  a ring in shared memory (memfd)
                                                                          │
heappopotamus serve                                                       │
  ├─ a thread drains the ring: the live chunks by address, their stacks ◀─┘
  ├─ /proc/PID/maps, process_vm_readv: regions, and the chunks' bytes
  └─ the map: lopan's index with every box placed (layout-given), texts, colours, changes
          │ lopan's remote protocol, on stdin and stdout
          ▼
lopan's window
```

- **The tap** (`src/tap.c`) stands in for the malloc family and writes
  each call into the ring (`src/tap.h`): an atomic add takes a slot, a
  sequence number says it is written. A free is written before the memory
  goes back and an allocation after it came out, so an address is always
  freed in the ring before it is given out again, whichever threads did
  it. The memory still comes from glibc (`__libc_malloc`...). Each call
  keeps up to 8 return addresses (`backtrace`, about a microsecond);
  `HEAPPOPOTAMUS_FRAMES=0` keeps only the caller, for next to nothing.
- **The model** (`src/heap_model.c`) is a table of live chunks by address
  and a table of stacks, each kept once. Whoever wants them takes a
  snapshot under the lock and works on it outside, so the ring is drained
  all the while.
- **The map** (`src/heap_map.c`) is built from a snapshot: groups,
  buckets, chunks, their text, the pointers between them, and every box.
  heappopotamus places the boxes itself (columns in address order) and
  says `layout-given` when lopan opens it, so lopan lays nothing out.
- **The protocol** (`src/heap_serve.c`): `open` starts the program,
  `changed` says whether events came (or a second passed, for memory
  written in place), `refresh` builds the map again, `index-delta` hands
  over what changed since the version the window has (or all of it),
  and `text`, `paint` and `hunks` a bucket's contents. A bucket's hash
  covers its text and its change marks, so lopan asks again exactly when
  either changed.

## Code

```
src/
  base_*, os.h, os_*   lopan's base and OS layer, copied as they are (keep them so)
  tap.h, tap.c         the tap and its ring
  heap.h               an overview of the rest
  heap_proc.c          the program: starting it, its mappings, its memory, its symbols
  heap_model.c         the live chunks
  heap_map.c           the map, in lopan's format
  heap_walk.c          the chunks a running program already had, read from its heap
  heap_bpf.bpf.c       the probes (eBPF) for attaching to a running program
  heap_bpf.c           putting them in, and taking their events
  heap_serve.c         lopan's remote protocol
  main.c               the `heappopotamus` command
toys/toy.c             a program with a heap worth looking at
tests/run.sh           end to end; LOPAN_APP=path/to/lopan-app also opens the map in lopan;
                       after `just caps`, attaching too
tools/embed.c          a file as a C array (the probes, into the binary)
```

## Known limitations

- glibc's malloc on Linux only. A program with its own allocator (Go, the
  JVM, arenas of its own) shows only what goes through malloc.
- Attaching needs privileges (`just caps`), and glibc's malloc in the
  program. Switching grain in lopan opens the program again, so it is
  attached to afresh and what was learned of call sites is lost. A chunk allocated before attaching has no call site, and on a
  glibc older than 2.43 without its main arena found, its fastbins'
  chunks would count as live.
- lopan asks whether anything changed at most every half second. A
  refresh takes about 85 ms to build at 10^4 chunks; lopan gets only the
  nodes that changed (`index-delta`), some 100 to 400 KB where the whole
  index is 3.3 MB. Boxes keep their places between refreshes so that a
  chunk coming or going moves little else. Beyond a few 10^4 chunks the
  map would need lopan to say what it shows (a viewport), so that only
  that part is built.
- Pointers are found by looking, not by types: a number that looks like
  an address is taken for one, and a pointer past a chunk's first
  kilobyte is not seen.
- Chunks freed and allocated again between two looks keep their address,
  so to the map they are the same chunk with new bytes.
