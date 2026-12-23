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

Without lopan, `heappopotamus index PROG` prints the map in lopan's
format:

```sh
dist/heappopotamus index --after 500 dist/toy          # by region
dist/heappopotamus index --site dist/toy               # by call site
dist/heappopotamus index --texts dist/toy | less       # and each bucket's text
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
  written in place), `refresh` builds the map again, `index`, `text`,
  `paint` and `hunks` hand it over.

## Code

```
src/
  base_*, os.h, os_*   lopan's base and OS layer, copied as they are (keep them so)
  tap.h, tap.c         the tap and its ring
  heap.h               an overview of the rest
  heap_proc.c          the program: starting it, its mappings, its memory, its symbols
  heap_model.c         the live chunks
  heap_map.c           the map, in lopan's format
  heap_serve.c         lopan's remote protocol
  main.c               the `heappopotamus` command
toys/toy.c             a program with a heap worth looking at
tests/run.sh           end to end; LOPAN_APP=path/to/lopan-app also opens the map in lopan
```

## Known limitations

- glibc's malloc on Linux only. A program with its own allocator (Go, the
  JVM, arenas of its own) shows only what goes through malloc.
- heappopotamus starts the program; it cannot yet look at one already
  running (`lopan heap:PID` says so).
- lopan asks whether anything changed at most every half second, and
  takes the whole index each time: some 3 MB for 10^4 chunks, built in
  about 80 ms. Fine up to a few 10^4 chunks; beyond that the map needs
  lopan's protocol to grow deltas and a viewport (planned with lopan).
- Pointers are found by looking, not by types: a number that looks like
  an address is taken for one, and a pointer past a chunk's first
  kilobyte is not seen.
- Chunks freed and allocated again between two looks keep their address,
  so to the map they are the same chunk with new bytes.
