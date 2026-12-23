# heappopotamus

<img src="docs/icon-initial.png" alt="" width="121" align="left">heappopotamus shows a program's heap as a [lopan](https://github.com/ailrk/lopan/) map you can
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
lopan heap:1234                      # attach to process 1234 (just caps, below)
just run                             # the toy, in a lopan window
```

What follows `heap:` is the program to look at, `heap:PROGRAM` or
`heap:PID`, not heappopotamus itself: lopan finds heappopotamus through
`remote.heap.lopan`. (`heap` is only the name these settings give it.
`remote.heap` can be any command that reaches another machine, `ssh
host` or `tssh host`, to look at programs there.)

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

- **Grains**: lopan's `g` picker offers heappopotamus's own: `address`
  (regions of memory) and `site` (call sites). Switching keeps the
  connection, so an attached program stays attached and nothing learned
  about it is lost.
- **Messages** in lopan's log (follow mode, `f`): the program started,
  attached (with how many chunks were found from before), events lost,
  the program ended.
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

### Only what is in sight

lopan tells heappopotamus what part of the map it shows (`view`), and
heappopotamus builds only that. The map always has its outline: the
program, its regions or call sites, and their buckets. A bucket's chunks
become nodes only while the bucket is in sight (or a screen around it)
and big enough there to be open, or holds the selection; any other bucket
is a single box whose text, a line per chunk, is made only if lopan asks
for it. Memory is read for the chunks shown, and for no others.

Boxes are placed as if every chunk were shown, from what is known of
them without reading their memory, and keep their size after, so a bucket
opening or closing moves nothing around it. Each box's place is given
from its parent's corner (lopan's `boxes-relative`), so a box that does
move takes nothing inside it along into the delta. What only came into
or went out of sight, or only moved, goes to lopan as `shown` and
`hidden`: lopan shows it without calling it a change, so follow mode
and `c` keep to what the program did.

How a bucket looks depends on how close it is, so that lopan has to ask
for as little as possible:

- far: a box with its name, the call site most of its chunks come from,
  how many, and its address (`tree_insert x21 555555585c10`); lopan
  asks nothing for it
- closer (two and a half times as big as lopan opens a box): its chunks,
  as boxes with their call sites, still without text
- close enough to read: the chunks' lines. Their text, colours and
  change marks come with the update that shows them (`t` records), so
  lopan asks for none of them; on a slow link, each would be a round
  trip on lopan's window thread

Over a link of 80 ms a round trip (lopan to burrita through tssh, say),
zooming in from the whole heap and panning took 30 s when every bucket
on screen was fetched as text, colours and changes apart, and takes
3.5 s now.

Measured on the toy at about 10^4 and 10^5 chunks:

| | 10^4 chunks | 10^5 chunks |
|---|---|---|
| everything shown (as before) | 84 ms, 3.3 MB | 884 ms, 34 MB |
| the outline, at open | 6 ms, 64 KB | 42 ms, 640 KB |
| zoomed in on a bucket | 7 ms, 210 KB | 43 ms, 170 KB |
| panning, a quiet refresh | 6 to 8 ms, 4 to 50 KB | 33 ms, 4 to 6 KB |

What is left at 10^5 is the snapshot of the live chunks and their
grouping, which still touch every chunk.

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
  `view` says what the window shows,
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
  program.
- The tap can't load into a program that has capabilities or is setuid
  (the loader ignores `LD_PRELOAD` there), nor into a static one; the map
  says so, and such a program can be attached to instead (unless static).
- `heap:` takes the program to look at, not heappopotamus: lopan finds
  heappopotamus through `remote.heap.lopan`. A chunk allocated before attaching has no call site, and on a
  glibc older than 2.43 without its main arena found, its fastbins'
  chunks would count as live.
- lopan asks whether anything changed about once a second, and is
  answered with only the nodes that changed (`index-delta`).
- Pointers are found by looking, not by types: a number that looks like
  an address is taken for one, and a pointer past a chunk's first
  kilobyte is not seen.
- Chunks freed and allocated again between two looks keep their address,
  so to the map they are the same chunk with new bytes.
