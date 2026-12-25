# heappopotamus

<img src="docs/initial.png" alt="" width="102" align="left">heappopotamus shows a program's heap as a [lopan](https://github.com/ailrk/lopan/) map you can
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
just test              # the properties (just props), then end to end, under the sanitizers
just compdb            # -> compile_commands.json, for a language server (clangd)
```

Open a program with lopan, naming heappopotamus as what reads it
(`--with` takes a path to it, as here after `just build`; or its name
alone, `--with heappopotamus`, once it is on the `PATH`):

```sh
lopan /path/to/program --with dist/heappopotamus                      # start it and show its heap
lopan /path/to/program --with dist/heappopotamus -- arg1 "arg two"    # with arguments, after --
lopan 1234 --with dist/heappopotamus                                  # attach to process 1234 (just caps, below)
lopan host:/path/to/program --with heappopotamus                      # a program on another machine (on its PATH there)
just run                                                              # the toy, in a lopan window
```

The map you see first is by call site: who allocated what, each
function's chunks in a box of its own (`list_push  2000 chunks`). Where
that cannot be known (a program attached to, whose chunks were there
before; a runtime's own heap, as Go's or Haskell's) it is by address,
and the window's log says so. `g` switches (below).

lopan runs `heappopotamus serve` and asks it for the map; no settings are
needed. (lopan 0.8.0 on: it speaks protocol 3, and asks which one
heappopotamus speaks before it opens anything.)

The program's output goes to `~/.local/state/heappopotamus/NAME.log`.
When it ends it waits there (with its memory) until you close the map,
so what it leaked is still on it. Closing the map ends the program.

### A program already running

```sh
just caps                           # once after each build: lets heappopotamus attach (asks for your password)
lopan 1234 --with dist/heappopotamus     # attach to process 1234
```

heappopotamus can't load its tap into a program that is already running,
so it attaches with eBPF instead: probes on the `malloc` family of the C
library the program has mapped, for that process only. Then, with the
program paused for a moment, it walks the heap for the chunks it had
before (see below); those show as `(found)`, with no call site.
Closing the map takes the probes out and leaves the program running.

The probes cost the program a trap into the kernel per call while they
are in. Measured on a loop that does nothing but `malloc` and `free`:
190 million pairs a second before, about 330 thousand while attached
(some 3 µs a pair, each call trapping on entry and on return), and back
to full speed the moment the map is closed. A program that allocates
now and then hardly notices; one that allocates in a tight loop runs
hundreds of times slower until the map is closed. Starting a program
yourself (`lopan ./prog --with heappopotamus`) uses the tap and costs far less.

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

- **A box's size is what it says, not what it holds**: a chunk is as big
  as its lines (its header, the 64 bytes shown, its pointers), a bucket as
  big as its chunks' boxes together. So a thousand chunks of 24 bytes are
  a far bigger box than one buffer of two megabytes: the map shows where
  the chunks are, and the stats panel and each name say the bytes
  (`big_buffer  2048 KB`).
- **Ids**, for lopan's search, `goto` and trail: a chunk is its address
  with `0x` (`0x55555556bfb0`), a bucket its region and range
  (`heap/55555556bc00+400`), a region or call site its name (`heap`,
  `site-list_push`), a mapping `map-` and its first address.
- **Grains**: lopan's `g` picker offers heappopotamus's own: `site`
  (call sites, the first met), `address` (regions of memory) and `shape`
  (a structure, below); `lopan PROGRAM --with dist/heappopotamus --grain
  address` starts by address. Switching keeps the
  connection, so an attached program stays attached and nothing learned
  about it is lost.
- **Messages** in lopan's log (follow mode, `f`): the program started,
  attached (with how many chunks were found from before), events lost,
  the program ended.
- **Stats** in lopan's stats panel: the live bytes, chunks, events a
  second (and events lost, attached); the biggest regions, each with its
  share of the heap charted over the last minute. Click one to go there.
- **Regions**: `[heap]` (the main arena), `arena 7f…` (a thread's
  arena), `mmapped chunks` (big ones malloc gives a mapping of their own).
  If the program moves the end of the heap itself (`brk`, `sbrk`), the
  `[heap]` box says from where and how often.
- **The rest of its memory**: by region, every mapping without chunks is
  a box of its own, in address order, as tall as it is big (a line for
  each doubling from a page), named for what it is: `[stack]`, `a
  thread's stack` (a thread's stack pointer is in it), a library (its
  parts as one: `libc.so.6  2 MB  r-- r-x rw-`), a library's zeroed data
  (`.bss`), `mapped by make_pool` (what the program mapped itself with
  `mmap`, less what it gave back with `munmap`), `anonymous` (mapped by
  something not seen doing it). Guard pages and the room arenas keep to
  grow into are left out.
- **Call sites**: the first function on the stack outside the C library,
  the C++ library and the tap. Functions are named from the ELF symbol
  tables; a program without symbols gets `toy+1234`.
- **Buckets** hold at most 32 chunks: a region's range is halved until
  each half holds no more. A bucket keeps its place and its name while
  what is around it changes.
- **Pointers**: every aligned word of a chunk (its first kilobyte) that
  falls inside a live chunk. A number that only looks like an address
  counts too, so these are marked as guesses (lopan's dotted underline).
- **Changes**, each of its kind and colour (lopan's): `new` (green:
  chunks or blocks born, or freed and given out again at the same
  address), `removed` (red: some went), `written` (orange: bytes changed
  in place), `busy` (grey, quiet: filled and emptied, as GHC's nursery;
  not a change to follow), `grew` and `shrank` (blue, violet: a region's
  size moved by 5% or more). A region takes its most telling child's
  kind, so one busy nursery doesn't light up the whole program. Inside a
  chunk shown, lopan's bars beside changed lines say what changed (hover
  them for what was there before).
- **Pause** (Space in the window): the map stays as it was, and the view
  is still followed: zoom in and the chunks there are shown, as they were
  (their bytes as read before the pause; a chunk first read during it
  says so). Everything else is as it was too: the mappings, the threads'
  stacks, whether the program still ran. One thing is read as it is now:
  what a runtime says a chunk is (`a Person`, a string's text), since a
  runtime reads on from the chunk as it likes. The program goes on and
  its events are taken all the while; Space again, and all that changed
  comes at once.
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

### A structure's shape

A list, a tree or a table is many chunks holding each other's addresses.
Select any chunk of one (a node in the middle of a list, a leaf of a
tree) and choose the grain `shape` (`g`, then `3`): the map is then the
structure that chunk is in, by call site, and nothing else.

A call site will do in place of a chunk: select its box by site (or
any bucket in it) and choose `shape`, and the map is every structure
that site's chunks make, and what they hold. So will any other box of
the map: a bucket, a region, or the program itself give the structures
their chunks are in (the program's: every structure there is). With
nothing selected it is every structure there is too, so the grain never
gives an empty map. Where each structure begins
is said in the name of its first chunk, and of the bucket it is in so it
can be found from far: `(head)`, or `(root)` for a tree.

It is found in two steps. First back, among the chunks of the same call
site: those that lead to the chunk selected (the list's nodes before it,
the tree's above it). Then on from all of those: every word that is an
address in another chunk is followed, and so on from each chunk found,
until nothing new turns up. So a node gives its whole list and what the
list holds; but not the variable or the struct that holds the list's
head, or one chunk would give the whole heap. Select that struct itself
to see all it holds.

No types are needed. A chunk's kind is its call site, and each site says
what its chunks make among themselves and what they point to:

```
item_new   5000 chunks  117 KB  a chain of 5000 by +0; +8 -> name_new
leaf_new   1023 chunks  23 KB   a tree of 1023 by +8, +16, 10 deep
both_new   100 chunks   2400 B  a chain of 100 by +0, back by +8
table_new  1 chunks     2048 B  200 words -> cell_new
list_push  4018 chunks  65 KB   a chain of 2009 by +0; +16 -> others of its site
```

The map is laid out in the structure's order, not by address. A chain
reads as text does: its nodes one under another in a box, the boxes left
to right, line after line, each node followed by what it holds. The
boxes are in cells of one size, filled from the end the chain does not
grow at, so a list pushed at its head gets its new nodes in the first
line and nothing else moves. A tree is
drawn as one: its root at the top, every node over the middle of what
is under it and a level below what it hangs from, so no two lines cross
and the levels have room. Its boxes are pieces of the tree (a node and
all under it if they are few, else the top levels of that): far out the
map is a tree of boxes, and near it one of chunks. Many small structures
made at one call site stand in bands, one under another, not in one
line across the map; and a table's chains each in the cell of the word
of the table they hang from, so entries put and dropped move no chain
but their own.

`+8` is where in the chunk the pointer is. Pointers between chunks of one
site are its own shape. Each is one of three things. It leads on: one
such makes chains and rings, several make trees. Or it is a way back (a
list's `prev`, a tree's `parent`): the fewest links are taken as ways
back that leave the rest chains, trees or rings, each pointing to a
chunk above its own; so a tree is a tree whether or not its nodes name
their parent, and whatever its children are (left and right, or a first
child and its siblings). Or it is to what the structure holds: chunks
that point no further (a node's name, got by `strdup` in the same
function), not counted in the shape. Each structure is counted by
itself: `5 rings of 4`, `a chain of 3 and a ring of 6`. Many pointers at
many places are a table. If no choice of ways back fits (a skip list),
no shape is named: the chunks are said to be linked by their offsets,
some reached more than once. A link only a few of a site's chunks have
is said with how few, `+16 -> leaf_new (1 of 100)`, and is no part of
the shape.

The links that make the structures (a chain's to the next node, a
tree's to its children) are in the index as edges of type `shape`,
between the chunks where they are shown and between their buckets where
not, and the map asks the window to draw them all (lopan's `all-links`:
an attribute of the root, so it holds at this grain only).

The shape is of the chunk or call site selected when the grain was chosen; for
another, go back to `address` or `site`, select it, and choose `shape`
again. It is traced anew at every look, so it grows and shrinks with the
program. What it cannot see: structures inside one chunk (a vector of
structs), links that are not plain addresses (indexes, tagged pointers),
and a number that happens to be an address is taken for a link. Chunks
found without a call site (a program attached to) are all one kind. It
reads 64 KB of each chunk, and stops at 200,000 chunks, saying so (and
says so too when a site's chunks point to their own in more places than
it keeps, four a chunk over all: only a dense graph does); if
that would leave the chunk selected off the map, the map is that chunk
and what follows it, and says that what leads to it is left out.

### Only what is in sight

lopan tells heappopotamus what part of the map it shows (`view`), and
heappopotamus builds only that. The map always has its outline: the
program, its regions or call sites, and their buckets. A bucket's chunks
become nodes only while the bucket is in sight (or a screen around it)
and big enough there to be open, or holds the selection, or a chunk the
selected chunk points to (its first sixteen pointers' buckets: so its
links are to chunks, and a chain of pointers can be followed step by step
with lopan's trail, however far apart memory has the links); any other
bucket is a single box whose text, a line per chunk, is made only if
lopan asks for it. Memory is read for the chunks shown, and for no
others.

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

Over a link of 80 ms a round trip (lopan to another machine through tssh, say),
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

## Other allocators and runtimes

glibc's malloc is built in. Others are described by a spec each, in
[`allocators/`](allocators/) (how to tell it is there, which functions
give out and take back its chunks, where their sizes and addresses are);
files of yours in `~/.config/heappopotamus/allocators/*.spec` are read
after them, and replace a built-in one of the same name.
[`allocators/README.md`](allocators/README.md) has the format.
`heappopotamus allocators [PROGRAM]` lists them, says what is wrong in
yours, and with a program, which it has.

| | how it is seen | without `just caps` |
|---|---|---|
| **jemalloc**, **mimalloc** | probes on their functions (stock, or prefixed: `je_`, `_rjem_`, `mi_`): their chunks in a region of their own, with call sites | not seen: the tap would put glibc's malloc in their place |
| **Python** | probes on pymalloc (`_PyObject_Malloc`...); each object named by its type (`str`, `dict`, your classes), read from its header | its type names for what goes through malloc (`PYTHONMALLOC=malloc`: everything) |
| **GHC** | its heap walked each look, from the block descriptors at the start of each megablock, in regions by kind: `gen 0, young (the nursery)`, `gen 1, old`, large objects, pinned, compact; each block group's closures by constructor (`Data.Map.Internal.Bin x85`) | all of it: walking needs no probes |
| **Go** | its mappings, named as Go names them (`Go: heap`, its stacks, the collector's) | the same |
| **OCaml 5** | its heap walked each look: the minor heap's live blocks (the young) and the major heap's pools, each block by its tag (records and variants by tag and fields, strings with their text, closures by their code: `Closure camlToy.fun_1006`, custom blocks by their ops); big blocks among malloc's | all of it |
| **JVM** | the JVM asked by a helper (`helpers/jvm`, with its own `jcmd`): the Java heap and the code heaps as regions, the heap's use and the classes that take the most of it in the stats panel | all of it |
| **tcmalloc**, **TBB**, **musl**, **PHP** (Zend) | probes on their functions (musl's in a static program too) | not seen |
| **Rust** | probes on its global allocator (`__rust_alloc`, mangled or not): Rust's own call sites, whatever allocator is underneath | what is underneath, through glibc's malloc |
| **GLib** | `g_malloc` and its kin left out of call sites (the program's own show); `g_slice` blocks probed | the call sites |

A program that uses one of these is started with probes in place of the
tap (it waits before running while they are put in, so nothing is
missed); `HEAPPOPOTAMUS_PROBES=0` starts it with the tap anyway, `=1`
always with probes.

Runtimes that need reading from the inside (`describe NAME` in a spec) are
plugins, one each: `runtimes/NAME.c`, built as `NAME.so` (GHC, OCaml,
Python, Go, the JVM, .NET, Node, the BEAM, PHP), loaded the first time a program's spec names
one, so a program loads only its own. Each defines a `Runtime`
(`src/heap.h`) with the hooks it has: walk its heap, describe a chunk, name
a mapping, say what each field of a page is (of a chunk, or of a heap of
its own: the Java heap, the .NET GC heap). Nothing else in the code knows a
runtime by name.

A plugin is looked for, by name, in `$HEAPPOPOTAMUS_RUNTIMES` (directories,
`:` between), then `~/.config/heappopotamus/runtimes/`, then beside
heappopotamus (`runtimes/`, or `../lib/heappopotamus/runtimes/` installed);
a spec may give a path instead (`describe ~/rt/foo.so`). The first found is
taken, so one of yours stands in for a built-in one of its name.
`heappopotamus runtimes` says which each is, whether it loads, and why not;
a program whose runtime would not load says so in its map's title.

A runtime of your own is one C file and a spec:

```c
#include "heap_rt.h"   /* the Runtime, and helpers to read the program: Rt_*, Proc_* */

static void foo_describe(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got,
                         u32 n, Arena *arena, Described *out) {
    for (u32 i = 0; i < n; i++)
        out[i].kind = Str8Lit("a foo");
}
static Runtime const Runtime_Foo = { .name = "foo", .language = "Foo",
                                     .describe = foo_describe, .also_malloc = 1 };
HEAP_RUNTIME_EXPORT(Runtime_Foo);
```

```
# ~/.config/heappopotamus/allocators/foo.spec
allocator foo
detect foo_init        # a function only programs with the runtime have
describe foo
```

`just runtime foo.c` builds it into `~/.config/heappopotamus/runtimes/`
(any `cc -fPIC -shared -Isrc` does; installed, the headers are in
`include/heappopotamus/`). A plugin carries the ABI it was built for
(`HEAP_RUNTIME_ABI`): one built for another heappopotamus is not loaded,
and is said to need building again. A spec's `helper` names a program of
yours instead, which heappopotamus runs without its privileges.

### What a page says of its bytes

lopan's pager shows a chunk (or a mapping) a page at a time, and the cursor
says what the bytes under it are, field by field:

- anyone's: a pointer to a chunk (its size, where it was made), into a
  mapping (a thread's stack, a library's variable), code (its function); a
  malloc chunk's header;
- with debug info (DWARF: C, C++, Rust...): a chunk's type, by the pointer
  its allocation site declares for it (`Node *n = malloc(sizeof *n)`), else
  by a typed pointer to it from a global; then its members, its base
  classes', text, enums, what pointers point to;
- OCaml: each block's header, its fields by its tag (ints, strings,
  floats, closures), what pointers point to; GHC: each closure's
  constructor, its pointers and words, boxed values; with the info table
  map (`-finfo-table-map`), each closure's type, the binding that made it,
  where in the source;
- Python (3.13 on), the JVM (HotSpot, JDK 21 on, compact headers or not),
  .NET (CoreCLR): each object's type and fields by name, from the runtime's
  own description of itself (CPython's `_Py_DebugOffsets`, HotSpot's
  `gHotSpotVMStructs`, CoreCLR's MethodTables and the assemblies'
  metadata): no debug info needed;
- Go: its heap walked by its spans, every object a chunk; an object past
  512 bytes (or a span of its own) by the type Go keeps with it (its
  fields by name: strings' text, slices' length and room), smaller ones
  by the program's debug info (compressed, as Go writes it);
- Node.js (V8): its heap walked page by page, each object by its
  constructor's name (`Person`), its properties by name and value from its
  map's descriptors, strings, arrays, from V8's postmortem constants
  (`v8dbg_*`, in Node's symbols);
- Erlang and Elixir (the BEAM): each process's heap (young and old) by its
  pid and registered name, its terms as Erlang prints them
  (`{person,<<"ann">>,30,#{id => 1}}`), its stack;
- PHP (the Zend engine): its heap walked by its chunks and pages (no
  probes), objects by their class and their properties' names, arrays
  with their keys, strings, references;
- the threads' stacks: each a region of its own, first on the map, each
  frame a chunk named by its function; its page says its variables by
  name (from the debug info), its caller's frame pointer, where it
  returns to. A thread is read where it waits in a system call; frames
  are followed by their frame pointers (`-fno-omit-frame-pointer`).

`heappopotamus index --fields NAME PROG` prints this for the chunks
named `NAME`, without a window.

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
  It stands in for `mmap`, `munmap`, `mremap`, `brk` and `sbrk` too: what
  the program maps itself. malloc's own calls of them stay inside the C
  library and never reach the tap, so they are not counted twice.
- **The probes** (`src/heap_bpf.bpf.c`) do the same for a running
  program: uprobes on the malloc family (with `valloc` and `pvalloc`) and
  on `mmap`, `munmap`, `mremap`, `brk` and `sbrk`. Those last see malloc's
  calls as well, so a call made from inside the C library is let be.
- **The model** (`src/heap_model.c`) is a table of live chunks by address
  and a table of stacks, each kept once. Whoever wants them takes a
  snapshot under the lock and works on it outside, so the ring is drained
  all the while.
- **The map** (`src/heap_map.c`) is built from a snapshot: groups,
  buckets, chunks, their text, the pointers between them, and every box.
  heappopotamus places the boxes itself (columns in address order) and
  says `layout-given` when lopan opens it, so lopan lays nothing out.
- **The protocol** (`src/heap_serve.c`, lopan's remote protocol 3):
  `open` starts the program; `refresh`, asked every look with its flags
  (`paused`: the map as it was, until a refresh without the word) and what
  the window shows when that changed, builds the map again if events came (or
  a second passed, for memory written in place) and brings the messages
  for the log; `index-delta` hands over what changed since the version
  the window has (or all of it), with the texts of the buckets that can
  be read; `files` the texts it still lacks, all at once, and a chunk's
  pages (its bytes, with what each is said to be: spans). `edit` writes a
  byte or a field of a page to the program's memory, if it is still what
  the page showed, and answers with the write that undoes it. A bucket's hash
  covers its text and its change marks, so lopan asks again exactly when
  either changed.

## Releases

The version is in `VERSION`, and what changed in `CHANGELOG.md`, under
"Unreleased" until it goes out. `just release 0.3.0` makes that part of
the changelog 0.3.0's, writes `VERSION`, commits and tags `v0.3.0`;
pushing the tag (`git push origin v0.3.0`) builds Linux binaries for
x86_64 and arm64 (Ubuntu 24.04, libbpf linked in: glibc 2.39 or newer),
tests them, and puts them on a GitHub release with that part of the
changelog. With nix, `nix run github:ailrk/heappopotamus` needs none of
it.

CI (`.github/workflows/ci.yml`) checks every push: the format, `nix build`
with the tests on x86_64 and aarch64, the tests with the sanitizers, and
a plain Ubuntu build, the one releases use.

## Code

```
src/
  base_*, os.h, os_*   lopan's base and OS layer, copied as they are (keep them so)
  tap.h, tap.c         the tap and its ring
  heap.h               an overview of the rest
  heap_proc.c          the program: starting it, its mappings, its memory, its symbols
  heap_model.c         the live chunks
  heap_look.c          a look at the program: what was there, as plain values (the only place that asks it)
  heap_memory.c        the program's bytes, from wherever they come: as it runs, or kept for a pause
  heap_map.c           the map of a look, in lopan's format (heap_map.h: what its files share)
  heap_page.c          a chunk's pages: its bytes, and what each field is
  heap_out.c           the output buffer all of it is written through
  heap_names.c         a function's name as people read it: C++ and Rust demangled
  heap_walk.c          the chunks a running program already had, read from its heap
  heap_bpf.bpf.c       the probes (eBPF) for attaching to a running program
  heap_bpf.c           putting them in, and taking their events
  heap_alloc.c         the allocators' specs, and which a program has
  heap_runtime.c       the runtimes' plugins: found and loaded by name, and what they share (heap_rt.h)
  heap_dwarf.c         debug info (DWARF 4, 5): a chunk's type, its members
  heap_helper.c        helpers: programs of yours a spec runs
  heap_serve.c         lopan's remote protocol
  main.c               the `heappopotamus` command
runtimes/              one runtime each, a plugin (ghc.c, ocaml.c, python.c, go.c, jvm.c, dotnet.c, node.c, beam.c, php.c, stack.c -> NAME.so)
allocators/            the allocators' specs
toys/                  programs with a heap worth looking at: toy.c, toy.cpp, toy.py, stack.c, hs/, ml/, java/, dotnet/, go/, node/, erlang/, php/
tests/run.sh           end to end; LOPAN_APP=path/to/lopan-app also opens the map in lopan;
                       after `just caps`, attaching too
tests/props.c          what must hold of the map whatever was seen, on made-up worlds (`just props`)
tests/same.py          two builds asked the same say the same (`just same REV`: for code moved, not changed)
tools/embed.c          a file as a C array (the probes, into the binary)
```

## Known limitations

- Linux only. Allocators are glibc's malloc and those of the specs
  (above); another (the JVM's, arenas of a program's own) shows as
  mappings (`mapped by …`), not as chunks, until it has a spec.
- GHC: its heap is read while it runs, so a walk may meet a block half
  written; it says where it stopped understanding (`then ?`). What an
  overwritten thunk left behind (slop, unmarked in an optimized runtime)
  is skipped by looking for the next closure. Profiled programs (`-prof`)
  have bigger headers and are not walked right.
- Go: its objects are on the map by walking its heap, not by the tap or
  the probes (a probe on return can't be used in Go, which moves stacks,
  and it frees by collecting): so they have no call site, and are not
  followed between looks as malloc's chunks are.
- The C library's allocations for itself (`fopen`'s buffer, `strdup`)
  call its own malloc directly and escape the tap; attached, the probes
  see them.
- A thread's stack is told only while the thread waits in a system call
  (its stack pointer is known then); a busy one is `anonymous`.
- Attaching needs privileges (`just caps`), and glibc's malloc in the
  program.
- The tap can't load into a program that has capabilities or is setuid
  (the loader ignores `LD_PRELOAD` there), nor into a static one; the map
  says so, and such a program can be attached to instead (unless static).
- A chunk allocated before attaching has no call site, and on a
  glibc older than 2.43 without its main arena found, its fastbins'
  chunks would count as live.
- lopan asks whether anything changed about once a second, and is
  answered with only the nodes that changed (`index-delta`).
- Pointers are found by looking, not by types: a number that looks like
  an address is taken for one, and a pointer past a chunk's first
  kilobyte is not seen.
- Chunks freed and allocated again between two looks keep their address,
  so to the map they are the same chunk with new bytes.
