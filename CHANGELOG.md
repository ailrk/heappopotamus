# Changes

The version is in `VERSION`; `heappopotamus version` prints it. What is
under "Unreleased" goes out with the next version (`just release X.Y.Z`).

## Unreleased

- By call site, a function's name says how many of its chunks nothing
  was found to point to (`none pointed to`, `12 not pointed to (480
  B)`): every chunk read whole, and the program's variables and stacks.
  Not at every look: again when twenty times its cost has passed, with
  its age said. It is not "leaked", and the README says why.
- A write stops the program for a moment (since the mend below); a
  program its user had stopped already (Ctrl-Z, a debugger beside it)
  was started again by it. It is left stopped now. And a program that
  would not stop within a second is not written. Found by QA.
- A call site's (or a region's) box is at the least half as wide and a
  quarter as tall as the biggest one's: a site of one chunk was a
  sliver without room for its name or for a layer's colour, though it
  may hold the most (the toy's buffer of 2 MB). Every site's place on
  the map changes once with this; nothing inside a site moves.
- What a structure is and where it is drawn are apart now: `heap_shape.c`
  finds it and says how the walk came to each chunk; `heap_order.c`, the
  map's, says where each is drawn, with the map's sizes. The maps are
  the same to the byte.
- A number that did not fit its field was written as another one
  (-3000000000 into an int as 1294967296; a text past 63 characters cut
  and written): refused now, as 4294967296 into an int was.
- A program that ended without a malloc or free since the last look was
  never told as ended (its end was noticed only with new events): told
  by the look after it now. Both found by the session of
  lopan-terraform.
- A write to the program's memory, or its undo, could go into another
  chunk: the edit said where and what the bytes were, not whose they
  were, so a chunk freed and another allocated at its address with the
  same bytes there (zeros, as a rule) took it. Found by the session of
  lopan-terraform. The edit now says which chunk (where it begins, when
  it was born), the program is stopped and its events all read while it
  is asked and written, and a write whose chunk is gone is refused. Not
  covered: a chunk found and not seen allocated, if it is freed and
  nothing takes its place.
- Three layers of its own, in lopan's panel: `memory` (the bytes a box
  holds, which its size cannot say), `age` (what has been there
  longest: by when it was allocated, so that time passing changes no
  value) and `growing` (what a call site or region gained over the last
  minute and did not give back, and where inside it). They add about
  half to the index and no node to a delta.
- The page said the map shows "what points to" a chunk: it shows that
  only of chunks in sight, and what a chunk points to always. Said so,
  on the page and under the known limitations; and on each chunk's own
  page, its second line ("What points to it: only looked for among the
  chunks on screen."), so that a chunk whose holder is out of sight is
  not read as one nothing holds.
- `shape` of a long list or ring took time by the square of its length:
  6 s a look for a list of 100,000, 23 s for 200,000 (found by QA; one
  loop went each chunk's whole way to its structure's first). Now 0.16
  and 0.31 s, as a tree always took. A test: twice the chain, about
  twice the time.
- Less memory for a big heap. A build of the map made a group for every
  chunk there might be and a bucket's lists for every chunk, where a
  heap has a few dozen groups and one bucket for some thirty chunks: at
  a million chunks 110 MB of each build were never used. And what was
  read of a chunk, and what its runtime says it is, were kept for every
  chunk though only those shown have them: 55 MB more of each build.
  What a build needs of every chunk only while it is made is given back
  when it is done (20 MB); a look keeps one list of its chunks, not the
  two or three it was put together from (30 MB of each look); and the
  table of live chunks is filled further before it doubles (100 MB at a
  million). And when the map is cut another way (`g`), what the other
  cut left is let go at once, not held until the build after the next:
  a program at rest kept it for good. In all, a million chunks of a
  running program: 810 MB before, 320 MB now; of one at rest, 675 MB
  before, 205 MB now; and a look takes no longer than it did. The map
  says the same, to the byte (`just same`); the first look after `g` has
  no changes to tell, as it has nothing before it.
- `shape` says so when a site's chunks point to their own in more
  places than it keeps (four a chunk, over all of the site: "too many
  links to follow them all"): what it tells of where a structure begins
  may then be wrong. It was passed
  over in silence; only a dense graph meets it.
- `shape` draws a tree as a tree: each node over the middle of what is
  under it, a level below what it hangs from, the levels apart enough
  for the whole to be about twice as wide as tall; no two lines cross.
  Its buckets are pieces of the tree, so far out it is a tree of boxes.
  Before, a level was a row of buckets, packed and wrapped, and the
  lines between them crossed everywhere. Many small structures of one
  site stand in bands; a table's chains each in the cell of their word
  of the table, and a chain's buckets in a grid filled from the end it
  does not grow at: a program that puts and drops entries, or pushes on
  a list, no longer moves every box at every look.
- `shape` with nothing selected (or the program) is every structure
  there is, not an empty map; a click in it no longer changes what the
  shape is of. The chunks a shape was last chosen of are freed
  when the program is closed (a few hundred bytes were left at `quit`,
  found by the sanitizers under QA's checker); a test changes grain and
  selection a hundred times at random.
- The map met first is by call site (who allocated what), not by
  address: a grid of boxes without names said nothing to someone new.
  Where the chunks have no site to go by (a program attached to, a
  runtime's own heap) it is by address, and the log says so. `--grain
  address`, and `g`, as before; the picker lists `site` first. The
  commands in the README and on the page name `dist/heappopotamus`, as
  `just build` leaves it (`--with heappopotamus` needs it on the PATH).
- A program started keeps none of heappopotamus's files: every
  descriptor but its three, the ring and the pipe that reports a failed
  exec is closed before it runs (two it opened for the program's own
  output were left open in it). And lopan's OS layer as of its e2d7871:
  a pipe to a helper is close-on-exec from the moment it exists, so no
  other program started meanwhile keeps an end of it and makes a read
  wait for ever.
- `shape` names what it finds more truly (found by QA on trees and rings
  of its own making). A tree whose nodes name their parent is a tree,
  and drawn from its root: the ways back are the fewest links that leave
  the rest chains, trees or rings, where before a child's parent pointer
  made its left and right look like ways back ("256 chains"). Several
  structures made at one call site are each counted (`5 rings of 4`).
  What fits no shape is given no name. A link few chunks have is said
  with how few (`(1 of 100)`). Past the limit of 200,000 chunks the
  chunk selected stays on the map. A property makes structures of known
  shape at random and asks their names.
- A third grain, `shape`: the structure one chunk is in. With any chunk
  of it selected (a node of a list, a leaf of a tree), the map is the
  chunks of its site that lead to it, and every chunk found by following
  their pointers, by call site;
  each site says what its chunks make (a chain, a tree and how deep, a
  list with a way back, a table) and which sites they point to, from the
  offsets of the pointers alone: no types, and no list of structures
  (`heap_shape.c`, `toys/shape.c`, `tests/shape.py`, and a property).
  The map is laid out in the structure's order: a chain as text reads,
  a tree level by level from its root, widening downwards.
  A call site selected in place of a chunk gives every structure it
  makes. Where each begins is named (`(head)`, `(root)`), and the links
  that make them are edges of type `shape` in the index.
- A chunk selected has what it points to shown as chunks too, wherever
  memory has them (the buckets of its first sixteen pointers' targets
  open with it, and close when another is selected): its links are then
  to chunks, and a chain of pointers can be followed one step after
  another in lopan (its trail), where a link into a bucket not open led
  to the bucket and the chain was lost. Selecting another chunk is a
  look again (what it points to is known by reading it).
- The map is made of a look, and no longer asks the program anything:
  what was there (chunks, sites, mappings, figures, how the program is)
  is gathered in one place (`heap_look.c`) as plain values, and the bytes
  are read through one small interface (`heap_memory.c`). A pause is a
  look and its bytes kept, so all of the map is as it was then (before,
  the mappings, the stacks and whether the program still ran were asked
  again while paused). What a runtime says a chunk is, it still reads as
  things are now.
- The process (`heap_proc.c`) no longer asks the allocators' specs or
  the runtimes anything: whether a frame is an allocator's own is said
  where call sites are found, and that a runtime has no malloc to tap by
  the runtimes. A symbol comes with its name as written too, and no
  longer with whose it is, so the plugin interface is 3
  (`HEAP_RUNTIME_ABI`): build your own plugins again (`just runtime FILE`).
- Fixed: a program that ended during a pause, the view moved in it, was
  shown as at the pause for good after resuming. Resuming always builds,
  and says so.
- By site, a refresh is as fast as by address (it was five times slower:
  28 ms for 100,000 chunks, from 140).
- Fixed: `serve` asked a message of an absurd size ended with "arena out
  of reserve"; it ends the talk, and the program it started, as at `quit`.
- Tests: `just props` checks what must hold of the map on made-up worlds,
  no program run (every node one box inside its parent's and over no
  other; the same seen again comes to rest and is no change; a pause),
  each from a seed that plays a failure again; one such world's index is
  kept as it is (`tests/golden/index.txt`, written again by `just golden`)
  so a change to the map that was not meant shows as a diff. `just same REV` asks two
  builds the same of the toys and compares the answers byte for byte.
  Tests keep the programs' logs with them, not in your own state folder.
- The Nix package no longer brings the compiler along (2 GB to 81 MB).
- AGPL 3 (`LICENSE`).
- Protocol 3: `hello` is the first question (answered with the protocol
  spoken here and by whom: `3`, `heappopotamus VERSION`; it starts
  nothing), and `open` answers four fields, without the number. lopan
  names heappopotamus on its command line (`lopan PROG --with
  heappopotamus`): no settings.
- Node 22 (V8 12.4): its pages are found too (their metadata is at the
  page's own start there, not apart), and the space a page is in by the
  word of the metadata that says it, found by its values.
- Fixed: .NET as shipped (a libcoreclr without symbols) was not read
  after all: the debugger's table (`g_dacTable`) holds each global's
  address, a word each, and was read as offsets of four bytes. Checked
  on a runtime with its symbols stripped, which the first fix was not.
- What is the machine's is in one file (`src/heap_arch.h`: a frame's
  record, the frame and stack pointers' numbers in debug info, whether
  the canonical frame address is fixed from the frame pointer); the stack
  plugin and the debug info reader ask it, and no other file asks which
  machine it is. On arm64 a variable clang places from the stack pointer
  is not read (those from the frame pointer are).
- Tests: which versions of each runtime's tools are read is said in one
  place (`reads`), and another version is skipped with why (JDK 17: 21 on
  is read), not failed; what is asked of one chunk is asked by its name
  (`index --fields`), not looked for among the first few thousand pages
  (C++'s `Bank`, Python's items: they failed when the map's order moved).
  The stacks' test takes any machine's addresses, and on arm64 asks only
  for the variables read there.
- The threads' stacks, frame by frame (a plugin, `runtimes/stack.c`, in
  every program: `detect *`): each thread's stack is a region of its own,
  before the others on the map (`Stack: main thread`, `Stack: thread NAME
  (TID)`), each frame a chunk named by its function, followed by their
  frame pointers from where the thread waits (a thread that runs is taken
  where it last waited; what is under the first frame pointer, a library
  built without them, is one chunk, the top of the stack). A frame's page
  says its variables by name and value from the debug info (those kept in
  the frame: `name = "frame-local"`, `list (Item *) -> ...`), its
  caller's frame pointer and where it returns to.
- Debug info types the heap from the variables in the frames too, after
  the globals: a list only a local points to is typed.
- A pointer to a chunk found by walking is said with its region's name
  (`Stack: main thread`, `Go heap: small objects`), not "walked".
- A runtime may put its regions first on the map (`regions_first`), and a
  program's threads are listed for it (`Proc_Threads`).
- lopan's remote protocol 3 (its first step; lopan 93f3ffd on refuses 2):
  `open` answers five fields (root, name, 3, flags, grains: no frontends
  to say there are none of); `refresh` carries a line of flags before its
  view (`paused`: the map as it was from the first refresh that says so
  to the first that does not; `all`), so `pause`, `resume` and `touch`
  are gone; a delta's marks are `node ID [KIND]` and `drop ID [KIND]`
  alone, `shown` and `hidden` kinds of them. A view where the flags go
  (protocol 2's body) is refused.
- Protocol 3, its second step: a page is asked through `files` (`ID`, or
  `ID` and its page K), answered `t ID TEXT SPANS HUNKS K`; `page` and
  the `c` and `r` records after it are gone. What is said of a piece of a
  page is a span, `LINE COL LEN CLASS [KEY [NOTE [DST [EDIT [PAGE]]]]]`:
  a byte's colour, key and note on one line, a pointer's link one span
  over its 8 bytes (and over its chunk's name after the row), with the
  page of a big chunk it points into. Spans come in order (line, column,
  the wider first).
- Protocol 3, its third step: memory written from the pager. A byte's
  cell in a mapping that may be written carries an id (its EDIT field:
  where, and what is there now); lopan's `edit`, `write EDIT TEXT`, writes
  it (`process_vm_writev`, with the access it is read by): a byte as two
  hex digits; a field of 1, 2, 4 or 8 bytes whole, as a number (`12`,
  `-3`, `0x1f`, `1.5`), or `x:` and its bytes. Refused, with why, if the
  bytes are not what the page showed any more (written since, or moved by
  a collector), if the value is none, or if the mapping is read-only (its
  cells have no id). The answer's undo is the write that puts the old
  bytes back. The program is not stopped for it: a pause holds the map,
  not the program.
- Protocol 3: `open`'s arguments for the program are fields of their own
  after the grain, each whole (`lopan heap:PROG -- one "two words"`), and
  the program is all of its field: an argument or a path with a space in
  it works. A program and its arguments in one field, split at spaces, is
  no longer read. The root answered is the program alone.
- `just compdb`: `compile_commands.json` for a language server, every C
  file with the flags it is built with.
- Fixed: the released binaries (`just package`) loaded no runtime: the
  package's own libraries replaced the link's, and with them the export
  of the program's functions the plugins call. What the plugins need is
  linked whatever the libraries are.
- .NET and PHP as they are shipped, without symbols: CoreCLR's globals
  from the table it exports for its debugger (`g_dacTable`), each told by
  its value (it was read by names only a build with symbols has); PHP's
  heap by its main chunk (a chunk at 2 MB whose heap is 64 bytes into
  itself) when there is no `alloc_globals`. PHP 8.3 too.
- Tests: a check's loop no longer ends the whole run when it fails (it
  did, without a word, under a plugin that would not load); the C++ test
  is skipped without python3 (the nix build has none).
- Four more runtimes, each a plugin, each walked without probes:
  - Go: its heap by its spans (`runtime.mheap_.allspans`), every object a
    chunk; what an object is by the type Go keeps with it (past 512 bytes,
    or a span of its own: its fields by name, from `internal/abi.Type`),
    smaller ones by the program's debug info. The runtime's own layouts
    from the debug info too, else Go 1.27's, each read checked;
  - Node.js (V8): its pages found by their headers, objects one after
    another, each by its constructor's name, its properties by name from
    its map's descriptors, strings (one-byte, two-byte, cons, sliced),
    arrays; all from V8's postmortem constants (`v8dbg_*`). The sizes of
    the kinds the constants leave out are learnt (the one that lands on
    the next object's map);
  - Erlang, Elixir (the BEAM, OTP 27 and 28): each process's heap, young
    and old, from the process table, by its pid and registered name; its
    terms read as the collector reads them and said as Erlang prints
    them, atoms by name; its stack;
  - PHP (Zend, 8.x): its heap by its chunks, pages and bins, the free
    slots off each bin's list; objects by their class, their properties
    by name, arrays' data with their keys, strings, references.
  Layouts none of them says are found by their values, once.
- Debug info compressed with zlib is read (Go's, a distribution's); a
  runtime may ask for a struct's layout from it (`Dwarf_Layout`). Go's
  strings and slices in debug info are said as text, and by length.
- `heappopotamus index --fields NAME`: what each field is of the chunks
  named so, a line each: the pager's notes without a window.
- A pointer field's note ending in `->` is finished with what it points to
  for every runtime, not only for debug info.
- Symbols of no size (marks: Go's `runtime.types`) are found by name.
- A chunk has a node only once its bucket is shown: a bucket not shown is
  sized from its chunks' lines, and its changes counted from its chunks,
  without a node (216 bytes) for each. A look at a million Go objects:
  0.55 s to 0.31 s; the map as it was, record for record.
- Faster looks on a big heap of a runtime's own (a million Go objects:
  0.77 s to 0.55 s): a walked chunk's region found once for its kind, not
  said again for each; the walk's chunks merged in by address, sorted only
  if their runtime did not give them so; each chunk matched with the look
  before in one pass, and only the nodes that can be asked for kept for
  the next.
- Debug info follows a pointer into a chunk past its start (after its
  allocator's header, or an element of an array): the objects from there
  on are typed (all of a Go slice's, not its first).
- The runtimes' plugin interface is 2 (`HEAP_RUNTIME_ABI`): `fields` and
  `mapping_fields` are given a page (`PageView`) in place of five
  arguments, with `Rt_PageHas` and `Rt_PageAt` for it; `Rt_Text`,
  `RtChunks`, `Rt_LowerBound` for what every runtime did its own way. A
  plugin built for 1 is said to need building again.
- Each in the file it belongs to: the pager (`heap_page.c`), the output
  buffer (`heap_out.c`) and the names' demangling (`heap_names.c`: text
  in, text out, no program read) were in the map's and the program's.
- Fixed: OCaml's last piece of the minor heap was left out when the walk
  stopped short with its list of chunks just full.
## 0.3.4

- Runtimes are plugins: each `runtimes/NAME.c` is built as `NAME.so` and
  loaded the first time a program's spec names it (`describe NAME`), so a
  program loads only its own. Looked for in `$HEAPPOPOTAMUS_RUNTIMES`,
  `~/.config/heappopotamus/runtimes/`, then beside heappopotamus; one of
  yours is a C file and a spec (`just runtime foo.c` builds it there).
  `heappopotamus runtimes` says where each is and whether it loads; a
  plugin built for another heappopotamus (`HEAP_RUNTIME_ABI`) is not
  loaded, and a program whose runtime did not load says so in its title.
- What each field of a page is, for every runtime, with debug info and
  without:
  - with debug info (DWARF 4, 5: C, C++, Rust...): a chunk's type, by the
    pointer its allocation site declares for it, else by a typed pointer
    to it followed from the program's globals (through objects made since
    the map's look too); its members, its base classes' (`std::vector`'s),
    text, enums, what each pointer points to. The type on the page's
    first line;
  - GHC, with the info table map (`-finfo-table-map`): each closure's type,
    the binding that made it, where in the source;
  - Python (3.13 on): each object's refcount, type, value (ints by their
    digits, floats, strings by their kind), items, a dict's keys table, a
    set's, a class's attributes by name (its shared keys), from CPython's
    own table of its layouts (`_Py_DebugOffsets`);
  - the JVM (HotSpot): the Java heap walked by its G1 regions, each object's
    mark word, class, fields by name and value (Strings' text, boxes'
    values, arrays' elements), from the JVM's own description of itself
    (`gHotSpotVMStructs`); JDK 21 to 27, compact object headers or not,
    references of 4 bytes or 8;
  - .NET (CoreCLR): the GC heap, each object's type and fields by name
    (strings, arrays, arrays of structs: a Dictionary's entries), from its
    MethodTables and the assemblies' metadata (read from their files);
  - a pointer into a mapping is named as the map names it (a thread's
    stack), or by the variable it is in (a library's data symbols).
  Every chunk has its pages, small ones too (one).
- Runtimes may say what a page of a heap of their own is (`mapping_fields`),
  keep what they read of a program once (`Rt_Kept`), and share one field
  builder.
- Symbols by name from the files' tables read once (each file was read
  whole again for each name looked up: seconds for a JVM); a file's
  contents not kept once its symbols are.

## 0.3.3

- A page's cells say a key's note once, on its first cell (lopan 0.7.1
  takes it for the rest): pages a third of the size.

- A page says what its bytes are, field by field (each field's bytes one
  cell's key, its note what it is), without debug info:
  - anyone's: a pointer to a chunk (its size and site), code (its
    function: `code: main (toy)`), a pointer into a mapping; a malloc
    chunk's header (its size, its flags) on the page's first line;
  - OCaml: each block's header (its kind, size, colour), its fields by
    its tag: ints, a string's text, floats, a closure's code and arity,
    a custom block's ops, and what each pointer points to (`-> String
    "late-7"`); a pool's header, free slots and slack;
  - GHC: each closure's info pointer (its constructor, or the function
    or thunk it is), its pointers and what they point to, its words, a
    boxed Int's, Double's or Char's value, arrays, IORefs, partial
    applications, indirections, slop.
  A runtime says its own (`fields`, beside `describe`).
- Runtimes each in a file of their own, in `runtimes/` (GHC, OCaml,
  Python, Go), listed in `runtimes/list.c`: the rest of the code knows none
  by name, only what its `Runtime` says (a Go program's "no malloc to tap"
  is Go's to say). Helpers (programs of yours) in `src/heap_helper.c`.
- Faster on a big heap: a look at a million chunks takes 0.6 s, not 3.3
  (each bucket's chunks of the look before were found by counting from
  the first). A region no longer moves all its boxes when one small
  bucket comes or goes (its gap was held to twice its smallest child's
  height): each such look had sent the whole map again, and lopan asked
  for every text again (70 MB at a million chunks).
- Paused, the chunks first seen are read at once, and kept in one pass:
  each was read alone, and kept by copying all kept before it.
- `HEAPPOPOTAMUS_PROF=1`: where each build's time goes, on stderr.
- A page's bytes are cells for lopan's cursor (`c LINE COL LEN KEY
  NOTE`): a byte's hex digits and its character under one key (its
  offset), lit together, with a note of what it is (`+0x1a4 = 0x42 66
  'B'`, and the chunk a pointer it is part of points to).
- A chunk's box with room for more than its first lines (a runtime's
  block, as tall as its fullest) is filled: more of its bytes, more of its
  pointers, the counts of what is left after them. Malloc's chunks in a
  program with a runtime (OCaml) are as tall as their text again, not as
  the runtime's blocks: they were big boxes, mostly blank.
- Pages for a mapping without chunks too (a library, a stack, Go's
  heap): its bytes as they are. Rows like the one before are folded into
  one line, as hexdump does.
- C++ and Rust call sites past their libraries: the C++ library's
  containers and strings (`std::vector`, `std::basic_string`...), a
  class's own operator new, and Rust's `alloc` crate (Vec, String,
  format!) are wrappers, so the site is who used them. A spec's names
  may have `*` anywhere and match the name as read (`alloc::*`); Rust's
  v0 names are read in full (impls, generics).
- A GHC block's box is as tall as it can get from the first, full or
  not, so a nursery block filling and emptying moves nothing; a small
  mapping's box is a line taller, for its name.
- A chunk the C library allocated for itself is named by the function
  that called malloc (`tsearch`, `add_alias2`), not by the outermost
  frame reached: past the C library's first frame (built without frame
  pointers) the stack is a guess, and that name often a wrong one
  (`__pthread_once`). Symbols' versions are dropped (`@GLIBC_2.2.5`),
  and run-once trampolines (`pthread_once`, `call_once`) are wrappers.
- GHC: a thunk once evaluated (a BLACKHOLE pointing to its value) is
  called an indirection, and a block is named by its most common closure
  of the program's own (`Main.Node`, `Data.Map.Internal.Bin`), not by
  them: a busy nursery was all "BLACKHOLE x36".
- A chunk found by walking its runtime says what it is, without
  "(found)".
- A bucket opening (or filling) where it was placed grows its columns
  down before it adds one: one more column made it wider than its room,
  and every region to its right jumped across the map as you zoomed in.
- A chunk bigger than its box shows has pages (`a ID pages N`, 4 KB
  each), for lopan's pager: `page ID K` reads that page now and answers
  it as a `t` record, in rows of 16 bytes, the pointers to chunks on the
  map coloured and named at the end of their row, each a link (`r`) to
  its chunk, or its bucket while that is closed. Nothing is kept: a
  page costs its read, once, when it is shown.

- Fixed: a node lit by its kind of change alone was sent without its
  records, so the window dropped its box and drew it anywhere (GHC's
  gen 1 shrunk and over gen 0). A test now applies the deltas as a window
  does and checks them against the whole index after every look.
- Call sites as people read them: C++ and Rust names demangled to the
  name alone (`os::malloc`, `node::cares_wrap::QueryWrap::ParseError`),
  the compiler's clones' suffixes dropped (`.isra.0`, `.lto_priv.0`);
  well-known wrappers left out of call sites (operator new, OpenSSL's
  `CRYPTO_malloc`, HotSpot's `os::malloc`, `xmalloc`...).
  `heappopotamus name SYMBOL` shows one.
- A Go program's title says Go, not "the tap did not load"; a small
  mapping's box is tall enough for its name.

- OCaml: the minor heap's pieces are cut on fixed windows, so they keep
  their addresses from one look to the next (they were cut from where
  allocation was, so every piece moved each look and the map was rebuilt
  from scratch).
- A bucket opens without moving what is around it: its chunks' lines are
  remembered once seen and guessed better before (a runtime says how many
  its chunks have; pointers are counted in), a closed bucket is given room
  to open in, and the pause's note is on a chunk's first line, not one of
  its own. Zooming in while paused moved boxes and the view.

- OCaml 5: its heap walked each look, without probes: the minor heap's
  live blocks and the major heap's pools, each block by its tag, strings
  with their text, closures by the function their code is, custom blocks
  by their ops; big blocks among malloc's chunks too.
- The JVM: a helper (`helpers/jvm`) asks it with its own `jcmd`, so the
  Java heap and the code heaps are named regions, and the heap's use and
  the classes that take the most of it are in the stats panel. Helpers
  may now send `stat` lines, and one named without a path is found
  beside heappopotamus.
- Specs for tcmalloc, Rust's global allocator, musl, PHP's Zend heap,
  GLib and Intel TBB. A spec's names may be `*SUFFIX` (Rust mangles its
  allocator's), and two names of one address are probed once.

## 0.3.2

- The test program's big buffer is 2 MB, always a mapping of its own
  (malloc takes a smaller one from the top of the heap when it fits), and
  the tests take a library's parts in any order (code first on arm64), so
  they pass the same on every machine.

- Attaching finds a big chunk (one malloc gave a mapping of its own)
  anywhere in an anonymous mapping, not only at its start: the kernel
  merges neighbouring mappings, differently by machine (arm64).

## 0.3.1

- Builds on arm64 again: the probes read Go's arguments by x86's register
  names on every machine; on arm64, Go passes them as C does.

## 0.3.0

- Pause holds: the bytes of a chunk first read during a pause are kept
  until it ends, GHC's block texts come from the walk made at the pause,
  and a thread's stack, once known, keeps its name.
- Buckets of chunks found by walking (GHC's blocks) are named by their
  region (`gen 0 x32`), not `(found)`.
- What each kind of change means, sent to lopan for its legend of the
  colours (shown on hover).
- A site for GitHub Pages, in `docs/`: a loop of the map live, the
  screenshots framed in the hippo's green, a dark mode, and a "Try it"
  button.
- CI on every push (format, nix build and tests on x86_64 and aarch64,
  the sanitizers, a plain Ubuntu build), and releases from a tag.

## 0.2.0

- lopan's remote protocol 2: `refresh` brings the view and the messages,
  `index-delta` what changed, `files` the texts the window still lacks.
- Allocators as spec files (`allocators/`; yours in
  `~/.config/heappopotamus/allocators/`): jemalloc, mimalloc, Python,
  GHC and Go built in. A program that uses one is started with probes in
  place of the tap. `heappopotamus allocators [PROGRAM]` lists them.
- Runtimes read from the inside: GHC's heap walked each look, by
  generation (the nursery, the old, large, pinned), each block's closures
  by constructor; Python's objects named by their type; Go's mappings as
  Go names them. A spec's `helper` runs a program of yours that names
  regions and chunks.
- Every mapping on the map, not only the heap: stacks (a thread's, by its
  stack pointer), libraries and their zeroed data, what the program
  mapped itself (`mmap`, with its call site), and where it moved the end
  of the heap (`brk`, `sbrk`).
- eBPF probes on `valloc` and `pvalloc`, and on the program's own `mmap`,
  `munmap`, `mremap`, `brk` and `sbrk`.
- Kinds of change in the window, each its own colour: new, removed,
  written, busy (filled and emptied, GHC's nursery), grew, shrank.
- Pause (Space): the map as it was, the view still followed.
- lopan's stats panel: live bytes, chunks, events a second; the biggest
  regions with their share of the heap, charted.
- Zooming without lag: buckets far away are boxes with names, chunks get
  their text only when it can be read, and texts come with the update.

## 0.1.0

- A program's heap as a lopan map: regions, buckets of addresses,
  chunks with their first bytes and the pointers in them, a link each.
- The tap (`LD_PRELOAD`) for a program heappopotamus starts; eBPF probes
  and a walk of glibc's heap for one already running (`heap:PID`).
- Built from what is in sight only, with boxes that stay put, and only
  what changed sent each look.
