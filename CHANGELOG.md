# Changes

The version is in `VERSION`; `heappopotamus version` prints it. What is
under "Unreleased" goes out with the next version (`just release X.Y.Z`).

## Unreleased

- **Look for a word, a number or bytes in all of the program's memory**: type it
  in the search (`/`), take the last row, `"word" in all of its memory`, and
  press `o`: whose the places are, and each place, what stands around it, and
  what it is in. Also in UTF-16; without capitals it is found with them, too. A
  number is looked for in 4 and 8 bytes. Bytes are typed as `de ad be ef`; an
  address, `0x55555555a650`, shows who holds it. What you look for is written
  nowhere. Also for a program you attached to: what it has in swap is left
  there, and the page says how much that is.
  By type, in Python, Haskell, Go, Java, .NET and Node.js each place is told by the
  object it is in, with its field (`Account.number, 32 B, +16`), and beside it
  stands who holds that.
- **A program you attach to stays in the foreground of its terminal.** It stood still as
  after Ctrl-Z while its heap was read, and for a moment at each value you changed. So
  its shell put it in the background, Ctrl-C no longer reached it, and `kill -9` of
  heappopotamus at that moment left it stopped. Now it stands still as under a
  debugger, and goes on by itself whatever ends heappopotamus. One that already runs
  under a debugger or `strace` can't be attached to: heappopotamus says who has it.
- Installing with nix no longer runs the tests, which took minutes: they are the flake's
  check `tests`.
- Attached at the very moment a thread is in the middle of `malloc`: its heap couldn't be
  read, and what it had from before was missing for the whole session. Now
  heappopotamus looks again a moment later, a few times if need be.
- **A program can be halted at what happens in its memory**: when more than so many of
  a type or of a call site live, when one more is allocated, when a block is freed, or
  one is freed twice. It stands in the very call, and the map is of that moment. Set it
  in the tab `halt when` (`o` on a box). Also for a program you attached to, on Linux
  5.17 or newer: the blocks it had before don't count for "more than so many".
  Where the machine is too busy to halt that one in time, a block freed twice is still
  said in the log, with who freed it both times.
- Less empty room on the map. A call site with few chunks has a smaller box, just big enough
  for its name. By shape, a table that is almost empty has room only for what hangs from it, and
  small trees stand under each other beside a deep one.
- **From a halt, or from any chunk, into gdb**: the tab `halt when` shows a command,
  `heappopotamus gdb PID`, to type in a terminal. gdb stands in the call that did it, at
  your line, with the block as `$block` and its type; the map goes on beside it, and the
  program when you leave gdb. No sudo: the program lets this one gdb in, only when asked.
  For C, C++ and Rust programs opened with heappopotamus.
- Halted in the very call, also right after you set it: a block that was made a moment
  before could be taken for the one waited for, and the program stood somewhere else.
- **A pause can halt the program itself**, opened or attached to: the map and all its
  pages are of one moment, and it goes on with Space, or by itself whatever ends
  heappopotamus. This needs a lopan newer than 0.11; with 0.11 Space pauses only the map.
- **What you chose stays marked** when you go to another grain, with lopan 0.11: a
  struct's chunks among all others by address, or whose call site they are. And `g`
  says what is missing where `type` can't be had.
- **A Node.js program opens by type**, with Node 22, 24 and 26: how many there are of
  each class, in the file it is from, what holds what, and each object's fields by
  name, its private ones, too. A plain object is called by its fields: `{what, n}`.
  Functions that pile up, such as a callback for each request, have a box of their
  own and show the variables they keep. Old objects that nothing leads to any more
  are told apart. A Node that isn't read by type says why, and so does a heap over
  1 GB.
- **What is said of an object is of one moment**, in every language. A program that wrote
  over an object while its page was read could have one's number beside another's name.
  What changes all the time says so at the end of its line: `changes while it is read`.
- **Debug info in a file beside the program is read**, as debug packages of Debian, Ubuntu or Fedora have it: types, lines and
  the names of functions of a stripped program. It is looked for where gdb looks, by the build id and `.gnu_debuglink`, and
  read only if it is of the very same build. Nothing is fetched.
- **C++ by type with debug info as distributions pack it** (made smaller by dwz): `Point in a list`, `long -> Point in a map`, and an
  optional by what is in it. They were told as `begins with _List_node<Point>`, and the optional by the library's own members.
- Debug info compressed with zstd (`gcc -g -gz=zstd`) is read, too. The map said there was none.
- The tab of all texts says from whom each is: the function that got the memory,
  a stack, a library's data. What is freed and still there is told as that.
- By type the map says how old it is, when that is five seconds or more: `as it was
  12 s ago`. A big heap is read only now and then, and nothing told you.
- **A C, C++ or Rust program that ends is read by type once more**, and what the map
  then shows was never freed. It was the last reading before, of a big program many
  seconds old. Its other threads stand still from its end on; they ran on. By call
  site, what nothing points to is asked once more then, too.
- A program that was killed stays on the map by type, as it last was; it went to by
  call site.
- **Attaching leaves alone what the system moved to swap**, and memory the program
  never touched. Big blocks stay there; pages of small ones come back once, as you
  attach, since each has malloc's own notes in it. What points to what isn't
  known then, and the map says so. `by type`, `shape` and a runtime's own heap
  still read all they show.
- By call site, pick a block or a chunk, and a line from who holds it ends at that
  very one, not at its site.
- **Chunks with the very same content**: the layer `copies` colours a call site by how
  many of its bytes are copies of another chunk, and its card says it: `127,994 of its
  200,911 chunks are copies of another: 10222 KB of 27 MB, 36 %.` That is jq with a file
  of 15 MB: each object has its keys' names for itself. Chunks of zeros alone are said
  beside. What a runtime keeps in a heap of its own isn't counted.
- **By type, one object has the editor its type has**: its bytes, and beside them its
  fields and who holds it; in C, C++ and Rust also what its bytes can be read as and
  where it was allocated. What can be changed at its type can be changed there. Before,
  it had one page, with its bytes at the very end.
- **By type, an object you choose shows its own lines**: what its fields lead to, and who
  holds it, each to the very box of that object where it has one, else to its thousand or
  its type. The lines follow as the program changes them. Who holds it comes a moment
  later than the rest, since all of the heap is gone through for that; 60 are drawn at most.
- Python by type: pages, and looks with an object chosen, come faster (0.05 s of 0.25 with
  300,000 objects): the program's code is only read where it is asked who made what.
- Go by type: an array says what is in it and how much of it its slice uses,
  `1 used of 4: [Person "person-0"]`, instead of `room for 4`. Where no slice was found that
  leads to it: `4 places`. In C++ and Rust a block of which nobody knows what is
  filled says so.

### Fixed

- On arm64 a program could end as soon as heappopotamus showed it, if a function with more than 256 KB of variables of its own
  allocated memory: gcc 13.3, Ubuntu 24.04's, writes a wrong unwind table for it.
- **Attached to a C or C++ program with a heap over 1 GB, its chunks from before are on the map**; it said only that they
  are left out. They are read for 0.7 s at most, 10 to 20 million chunks, and as many as half of the memory that is left
  has room for. The heap isn't copied any more, so that takes less memory, and at most a third of the time it took, in
  which the program stands still.
- Attached to a Go program, the first message said that its heap had 0 chunks from before, with all its objects on the map.
  It says now that Go's heap is read at each look, and of any other program that the chunks it counts are malloc's.
- Attached to a C program with a heap too big to be read whole, with glibc 2.42 or older: some freed chunks of a thread's
  newest heap stayed on the map.
- By type, all variables of a thread were missed when what an earlier call had left on its stack looked like its frame. So
  what only they lead to had no type, and a Rust list that had moved could show items it no longer has.
- Blocks held only from a thread's stack are no longer said to be "not pointed to" when that stack lies beside other memory.
  With 32 threads that was nearly all of them.
- `heappopotamus index --pid` of a program with millions of blocks could take all the memory there is: written out, a block
  takes three times what it does in the window. It reads fewer blocks now if memory is short, and says how much it left out.
- In an optimized Rust program two lists or two channels whose items look the same in memory could be told as one type,
  as the compiler makes one function of several that are the same to the byte: which type it was called for is read from who
  called it now. Where that can't be told, it stands under `type not known`; only of two functions written out for two types
  of the same size, `fn a() -> Box<A>` and `fn b() -> Box<B>`, one may still be told as the other.
- Attached to a program that allocates millions of times a second, no event is lost at the start any more; hundreds of freed
  blocks stayed on the map for good. Where events are lost all the same, the map says at its top that such blocks may stand there.
- A Rust list that was moved out of a `Box` that stands there yet says `room for Job`, and not how many were in it before.
- In a Rust program whose library has no debug info, paths that are put together and names that a folder is read for are
  texts, no longer `type not known`.
- By type, a .NET or a Java program that allocates without a pause was missed at about every second look, and its types'
  pages were often without rows: its heap is read right after a collection now, when it is small and there is time until the
  next one.
- A runtime of your own has to be built again: its interface has a new number (7). New in it: `objects_at`, whose the addresses are
  that a search found ([docs/by-type.md](docs/by-type.md)).
- Python by type with `PYTHONMALLOC=debug`: an object's size went 16 or 32 bytes past its end. Haskell by type with
  `--nonmoving-gc`: a thread's size went into what lies behind it.
- The tab of all texts showed the filler at the end of arm64 code as text, on machines with pages of 64 KB.
- **A thread's stack that you chose stays that thread's.** In a program whose threads come
  and go, its box became another thread's once the first had ended.
- **How tight a C, C++ or Rust type's objects lie is right for those from before you
  attached, too.** They were counted with malloc's room, 40 bytes for one of 32.
- **Attached to a C or C++ program, a plain buffer is no longer taken for a row of structs**
  because its size happens to fit: 30,000 bytes were 1,250 `Elem`. What its function made
  before you attached isn't known, so it has no type, unless a pointer says one.
- By type, an object you follow lies in its own place among the others of its type. Of a
  type with more than 5,000 it lay across the boxes of its thousands.

## 0.5.1

### Mended

- C by type: with very many objects (seen with 1.3 million) heappopotamus ended
  at a page of a type's `values`, after taking gigabytes of memory. Such pages
  also come much faster now.
- Haskell by type: on a busy machine objects that live could be shown as
  gone, and as new a moment later, if the program began to collect all of its heap just
  as heappopotamus read it.
- A script that starts the program in its place: now and then it wasn't said that the map is
  the program's, if that one was there before heappopotamus had looked for the first time.

## 0.5.0

Speaks protocol 3, as lopan 0.9.0 does. The editor needs lopan 0.10.0 or newer.

### New

- **A C program's map by type**, if it is built with debug info (`cc -g`): so
  many of each struct, in the file that declares it, what points to what, and
  each one's fields and who holds it. It is read from the program as it is:
  who made a piece of memory and every pointer to it say what it is. Where they
  disagree, or say nothing, it stands under `type not known`, by the function
  that made it; and what is more than its struct says `begins with` it. A
  type's values can be changed there, as in a call site's box. The map opens
  so now; `g` has the call sites, as before. Only from malloc.
- **And a C++ program's**, if it has debug info: with GCC's library (libstdc++;
  tried with GCC 13, 14 and 16 and with clang) and with clang's (libc++ 19, 20,
  21 and 23): an object of a class with virtual functions is told by itself,
  also behind a pointer to its base class: `Dog`. What a `std::map`, `set`,
  `list`, `unordered_map` or `shared_ptr` holds stands there as that:
  `std::string -> Person in a map`. A list has as many as are in it, a
  `std::variant` and a `std::optional` say what is in them, and values read in
  one line: `{"key-1": 1, "key-10": 10, ...}`. Where only a function's own
  variables hold a list it may say `room for Seat`, as nobody knows how many are
  in it. The values are only to look at, and what a union holds isn't read.
- **And a Rust program's**, if it has debug info (a release build with `debug =
  true`; tried with Rust 1.83, 1.92 and 1.100): how many of each type, also
  those in a `Vec`, a `VecDeque` or a `HashMap`, and their values as Rust writes
  them: `Some("nick-4")`, `{"one": 1}`, and behind a `Box<dyn Animal>` the type
  it is, `Dog {"rex", 30}`. How many are in a list isn't known if nothing that
  is found holds it, as one in use by a function that is at work, if two
  variables contradict each other (`let w = v` leaves the old bytes in `v`), or
  if it is a queue of plain numbers that goes round the end of its memory: then
  it says `room for Job`. Not read either: what a union or a `MaybeUninit`
  holds, and numbers of 16 bytes. The values are only to look at. In an
  optimized program two lists or two channels whose items look the same in memory
  can be told as one type, as the compiler makes both with one function: a list
  that nothing found holds then says `room for` the other's type, and what waits
  in a channel is read as the other's; where a pointer shows it, the channel
  stands under `type not known`.
- **A Python program's map opens by type** (3.12 to 3.14): your classes, how many
  there are of each, and what they hold: `Report  x20  4.8 KB, holds 130 MB`
  in a script with pandas. It needs no privileges and no PYTHONMALLOC: the
  objects are read where Python keeps them.
- **A Haskell program's map opens by type**: its own modules and in them
  their types, how many of each and how many bytes; what was put off and not
  computed yet, by the place that made it; the libraries' types and the
  runtime's own closed beside them. The first line says what all of the
  program's memory is made of. Each type says how much it holds of
  the libraries' types, about, and `growing` goes by that: it leads to the
  `Session` and not to its strings. The other grains are under `g`, as before.
  In a program that collects hundreds of times a second what has just outlived
  its first collection may be gone before it is read: its size then stands in
  `in use, not read`.
- **A .NET program's map opens by type** (.NET 8, 9 and 10): its own classes,
  how many of each and how many bytes, with their names as C# writes them;
  what its packages and the framework have, apart; what holds what, as the
  collector itself follows it. An object's fields with their values, structs,
  enums and dates among them, a List's and a Dictionary's items, and what
  holds it.
- **A Go program's map opens by type** (built with Go 1.22 or later, tried with 1.26 and 1.27): your
  types, how many there are of each, their fields by name, a map by its entries, a
  closure by what it holds, and who holds it: a field, a variable, a goroutine's stack.
  What is dropped and not collected yet is said apart.
- **A program on the BEAM (Erlang, Elixir, Gleam) opens by type, too**: its
  processes are the boxes, by the name each is registered under or by the
  function it was started with (many started alike are one box), and beside
  them the ETS tables. In each its terms: `%User{}`, `{person,_,_,_}`,
  `#{id, name}`, lists, binaries, and the messages waiting for it. Large
  binaries stand with the process that keeps them, apart those of which it
  uses a small part only and those held by garbage alone: the usual ways a
  program of the BEAM grows. Your applications' processes come first, your
  dependencies', Elixir's and OTP's after them. OTP 27 and 28.
- **A type opens its objects**: their bytes, each under its name, as a C
  struct's; or all values in a table, the fields as columns. Beside them the
  fields of the one you stand on, who holds that very one, and where what
  isn't computed yet was made. The links from object to object are there: a
  click in the bytes or the table only chooses, in C's as well. A long text or
  list is cut, with its length beside it; stand on it, and `value` has it whole.
  Read only.
- **By type, near a type, each of its objects has a box of its own**, up to
  5,000; a type with more opens into groups of 1,000. A box stays with its
  object, in its place, also where a collector moves that in memory; what is new
  lights up, and what is gone leaves its place empty for a look. Where it can't
  be told whether an object is new or was changed, the type's box says of how
  many, and the page of one that may be another says so. For C, C++, Rust,
  Python, Haskell, Java, .NET, Go and Erlang; not for OCaml, PHP and Node.js,
  which have no map by type yet.
- **How tight things lie**: the layer `spread` colours a box by how many cache lines its
  chunks are on, for those that would do side by side; in `shape`, by how many steps
  along a structure lead to another page. By type for C, C++ and Rust; for
  Haskell, Python, Java and the others not yet.
  A box's card says it in words: `On 38 cache lines, 16 would do side by side: 2.4 times
  as many.`, `24 steps, 21 of them to another page.`, and in `shape` the links to the same
  page and to another one can be turned off apart. Over a box's bytes it is said in
  numbers: `on 41 cache lines, 16 would do side by side`; in them the `+` of a row
  stands out where a cache line begins. It says where things lie, not whether it hurts.
- **In lopan's editor a panel says what a chunk is**, in parts: the fields
  of its struct in a table, with the structs in it and what its pointers
  lead to; what the bytes may be read as, the likeliest first; the source,
  from your files: where the struct is declared and which line allocated the
  chunk; and the pointers to it and from it. Needs lopan 0.10.0 or newer;
  an older one shows the pages as before.
- **Which line made it**: beside an object, and on its type's tab, the places in
  the source where such are made, how many each made, and the line itself. A
  Haskell program says it if built with `-finfo-table-map
  -fdistinct-constructor-tables`; Python with `PYTHONTRACEMALLOC=10`, and
  without it the lines that may have made one.
- **By call site a Haskell or Python program shows its own code**: a box for each
  module, and in it the lines that made what is there: `grown, Types.hs:24
  x40,000  1.2 MB`. A line opens as a type does: its objects as bytes and as
  values, with the panel beside them; on its tab `made` what it made, and the
  source around it. All
  of it was one box before, `not seen being allocated`. Where the program doesn't
  say its lines, the same modules stand there with the same sizes, and what
  would tell the lines: the switches above.
- **A Haskell record's fields have their names** there, and those unpacked
  into it (`from.px`), with numbers shown as what they are declared: an Int8,
  a Word, a Char; and with their types: `String`, `[Int]`, `Map`, and what a
  record unpacked there is. Read from the program's own code, without special
  flags; it needs GHC 9.8 or newer, or `DuplicateRecordFields`, and symbols.
- What GHC makes for itself is said in words (`a wait for a TVar to change`,
  `an STM transaction's log`), and what is built into Haskell (`ByteArray`,
  `TVar`, `MVar`) is in `GHC.Exts`.
- A record in a record folds out under its field, as a struct in a C struct
  does, three levels deep.
- In C a struct's fields all stand in the panel, also those behind a long
  array: that opens in parts of a hundred, `[100 to 199]`, each in its turn.
- **Blocks, regions and call sites have pages too**, not chunks alone: the
  bytes of all their chunks, one after another, each named. In the editor
  a second tab, `values`, has a row for each chunk and a column for each
  field, to be changed there.
- **Read these bytes as a type you pick.** Where a chunk's type isn't known,
  or was guessed wrongly, the panel lists the program's types that fit: press
  `e` on "this chunk" or "all of this call site" and type a name, its
  beginning or its number. It is marked as your choice; `-` or `u` takes it
  back. Choosing writes nothing into the program. Needs its debug info.
- **All texts in the program's memory**, on a tab of its own box: how often
  each stands there, those first whose copies take the most; beside one, all
  of it and its places. Read when you open the tab, in UTF-8 and UTF-16. For a
  program you started, not one attached to.
- By call site the frames of the threads' stacks have a box of their own, and are
  no longer `not seen being allocated`. What Go made is called that; and Java's
  map says that its objects are told by type.
- A stripped program has a box for each function, as one with symbols does, called
  by where the function begins: `bank+1370`. It had one for each call of malloc.
- By type a program that hasn't collected yet shows its own types by what was
  just made, and says so. It had looked empty.
- Types of which nothing is left leave the map: for two minutes they stand in
  one small box, `nothing now`.
- By address, the generations of a Haskell heap say how far they are filled:
  `GHC gen 0, young (the nursery)  5108 KB, about 40% filled`.
- By call site the map says who points to whom of all chunks, not only of
  those in sight: `account_new` is used by `customer_new`, wherever one is.
- Chunks nobody was seen allocating stand in `not seen being allocated`, no
  longer in `(found)`; and a block in its call site's box is called by its
  number of chunks, not by the site once more.
- In the editor the bytes have their numbers above them, 00 to 0f, which stay
  in sight. The bytes of a pointer are bytes like the others, in a colour of
  their own; the panel is where it leads from. With a lopan that draws
  tones, each field's bytes stand on one. In a block or a region each
  chunk's type and address stand beside its first row, where the window has
  room, else above it. Needs lopan 0.10.0 or newer.
- In lopan 0.10.0 or newer a box says what it is: a program, a region, a
  call site, a block, a mapping. It was called a file or a dir.
- Between releases `heappopotamus version` says the commit, too:
  `0.4.1+a1b2c3d`.
- Text can be written as text, and an enum by its name.

### Changed

- A spec's line `abi go` is refused, and why is said: arguments are read as
  C passes them. Nothing used it, as Go's heap is walked and not probed.
  `abi sysv` may stay.

### Fixed

- **Attaching to a program with several threads could bring the kernel down,
  on Linux 7.2 and 7.3**, with every version up to 0.4.1. A fault of newer
  kernels, set off by how much stack our probes used: they use little now,
  and keep nothing where another thread could write over it.
- **Of a Node.js heap over 1 GB only the first GB is read, of a PHP heap over
  512 MB the first 512 MB, and the map didn't say so.** Its top now says how much
  is left out.
- **Attached to a C or C++ program that had a big heap already, the map lacked much
  of it, without a word**: a heap over 1 GB, of a thread's own heap what is over
  64 MB, a single block over 1 GB. The threads' heaps are read now, up to 1 GB more
  of all together, and such blocks are found; of what is still not read the top says
  how much it is.
- **Attached to a program with very many small blocks, heappopotamus could take
  more memory than the machine had** (over 6 GB for 25 million), and the system
  then ends a program. What is there before you attach may take half of the free
  memory now; if the main heap has more blocks than that, it is left out, and
  the top says so.
- Attached to a C or C++ program just as it gave memory back at its heap's end,
  the map could lack its whole main heap, without a word. That heap is read now. If
  malloc is caught at work and the heap can't be read, the top says so.
- Attached: a big block from `posix_memalign` or `aligned_alloc` that was there
  before stood at a wrong address, a little before its own, and stayed on the map
  when it was freed.
- What `posix_memalign` gives out is seen with jemalloc, mimalloc, tcmalloc,
  TBB's and musl's allocators, too: its answer 0 was taken for a failure.
- **Attaching to a program that forked, as the workers of many servers do**: most of what it had was missing from the map,
  without a word, once its heap had grown after the fork.
- A program whose C library is older than the one heappopotamus was built with
  (nix's, on another Linux) can be opened. It was ended at its start: `version
  GLIBC_2.38 not found`. Now any from 2.17 on (2012) will do.
- The stacks of all threads are on the map with new systems too (glibc from 2.42, Linux from 6.13). Most were missing there,
  and what only their variables point to had no type.
- By call site and by address, an array of a thousand pointers, `struct Session **`, could be called `struct Session[250]`,
  which is just as big, if its page was the first one opened. Now what points to it is heard first, whichever page is
  opened; where that and the line that made it contradict each other, no type is said.
- A program you open begins with no signal ignored, as from a terminal. SIGPIPE was: a script's endless writer into `head`
  never ended.
- A program that another one starts in its place (exec) is followed: what it has from malloc is on the map.
  Of nix's Python with packages, a wrapper that starts the real one, lists and all that is bigger
  than 512 bytes were missing, by type as well. So it is with a script that ends in `exec`. Not into
  a program that heappopotamus isn't sure to get into unharmed (linked statically, setuid, not glibc's): then it is said.
- A size read from the program that is nonsense could end the map, or make heappopotamus write past its own memory. In the
  one place that most of the languages read through, such a piece isn't read now.
- A program you open gets all its arguments. It got the first 62, and nothing said so; an empty one at the end was lost, too.
- A program you open has no variable of heappopotamus's: a `bash` handed them on to what it ran.
- A program linked statically, as Go's often are, hung for ever at the first other program it ran (`git`, `uname`): that one
  was taken for the program you opened, and held at its end.
- In a Haskell program that collects many times a second, one field in some hundreds showed the value of another object that
  had come to its place. What isn't known for sure is `?` now; with `--nonmoving-gc` that is so for all that a field points to.
- By type, a row of a Python program that replaces its objects all the time could show the number of one object and the name
  of another. All that a row says is of one moment now; a value that changes too fast for that is `?`.
- By type, a Go program that allocates without a pause was never shown: it collects hundreds of times a second, and the map
  said "its heap is being read: 1 %" for ever. It is there at the first look now, and what is said of an object is of the
  time when it was counted, if a collection came since.
- With the rights for probes (`just caps`), a Rust program's memory is on the map once: Rust's allocator and the malloc
  under it both reported it, and by type the map was empty. Opened, it is seen by the tap now, as without the rights, if it
  uses malloc; its call sites are the program's own again. A spec can say so: `over another`, `malloc SYMBOL`.
- By type, a program whose memory is from another allocator than the C library's malloc (jemalloc, musl's in a static
  program), and that has debug info, is shown by call site, with the reason, for as long as that is so: its map by type was empty.
- Attached to a program, no living block is missing from the map any more. Many alike,
  with the same text in each, were taken for freed ones that malloc keeps.
- Attached to a program that makes and frees all the time, a block that had
  just changed hands is no longer given the type of what was there before.
- Of a Python program you attach to, all objects are counted: 64 KB of them could
  be taken for one big block of malloc's.
- On Linux 6.6 a Go program you open is read. It was said to have no symbols.
  There a C program's variables that begin as zero can be changed now, too.
- An OCaml program without its symbols has its young heap on the map, too.
- A Go program without its symbols (`-ldflags=-s`, or stripped, as docker's
  are) is known as one, and why its heap can't be read is said: it was said
  that the tap hadn't loaded. A spec can detect by a section's name.
- By call site, by address and in `shape` strings of a Python program pointed to each other: their letters, hashes and what
  was left in their memory read like addresses. Only what an object refers to is a line now.
- A program that a script starts later in its place (a wrapper that gets
  things ready first) has the grain `type` too: it wasn't offered under `g`.
  If you chose no grain, the map goes to it by itself once the program runs. Also if the
  runtime is loaded only after the program has had memory for a while, as
  the JVM's is; but not once you stand on a box. If the script runs the
  program as its child instead, the map says which one to open.
- `heappopotamus index` took many times what the program has: gigabytes, for a Go service of 112 MB. It is written
  out as it is made now, and takes about a fourth. With `--texts` or `--fields` it is kept whole, as before.
- A program in a container, or one whose file was deleted while it runs, has
  its functions' names and its types: its own files are read, not what stands at the same
  path outside.
- **Built with a newer clang (21, as `nix develop` has), heappopotamus could
  attach to nothing**: the kernel refused the probes. The downloads were
  not affected.
- Go: while a program grows fast, objects that were no more could be shown
  over living ones.
- **A changed value could go to a wrong place in the heap of Haskell, Java,
  .NET, Node.js, OCaml, Erlang, Go, PHP or Python (where its allocator isn't
  probed), or on a thread's stack.** Where
  the object had been moved or freed meanwhile, what you typed went to where
  it had been: mostly to no effect, now and then into another object.
  Nothing there can be changed any more, and the page says why. Nor can what
  malloc gave out unseen (behind a wrapper script), or memory a program maps
  for itself. What malloc was seen to give out can be, as before, and
  variables. In 0.4.1 and older, don't change values in anything else.
- **A block you selected or are reading stays on the map** while there is a
  chunk in it. A block was cut in two for one chunk more, and the
  selection was gone with it. One that nobody looks at is cut later now, at
  64 chunks, and joined again at 16.
- On arm64 the variables in a stack frame of GCC's are read, and what only
  they point to is typed; a frame on the map is the function's own, where
  before it could hold a part of its neighbour's.
- **OCaml's major heap is read whole; 0.4.1 could miss most of it and did
  not say so.** That its notes said "OCaml 5.2 to 5.5 are read whole" was
  wrong: pools whose memory the system had joined with the young heap's
  were passed over, in one program 70 of 104. The live blocks are now as
  many as OCaml's own collector counts, on 5.1 to 5.5. Where pools can't
  be read, the map says that it shows a part, and how many are missing.
- **OCaml 5.0 and 5.1 are read too**, their major heap as well as the young.
  5.0 is read by its source; it has not been tried on a program.
- A program that a wrapper script starts is always seen to be another than
  the script. On a busy machine it could go unnoticed, for good, and the
  shell's chunks stood over the program's memory.
- **Closing the map ends all that the program started.** Of one started by a script
  only the script ended, and the program ran on unseen. What the script meant to
  leave running ends as well. A program you attached to runs on, as before.
- A runtime that comes after the first look is recognised: a wrapper script
  that starts Python, Go or Node.js after a while, or a library loaded late.
- A union in a program built by GCC has its first member shown.
- An enum's value below zero is shown by its name, not as 4294967295; an
  `unsigned char` of 200 is 200, not -56.
- An array of texts (`char names[3][6]`) is shown as its texts, and not as
  one of 18 letters. Other arrays of arrays have both indexes.
- When a program has started another in its place, a page no longer shows
  the new one's bytes under the old one's names until the next refresh.

### Known limits

- On arm64, a program with a function that has more than 256 KB of local variables can end as it
  is started with heappopotamus, if it was built with certain GCC versions (seen with 13.3): the
  compiler's unwind tables are wrong there. To be mended after 0.5.0.
- Attaching to a program in the foreground of a terminal can put it in the background: its shell
  takes it for stopped, and Ctrl-C no longer reaches it (`fg` brings it back). If heappopotamus is
  killed while it reads the heap, the program stays stopped (`kill -CONT PID` starts it). To be
  mended after 0.5.0.
- Opened by address or by call site, a page can once in a while mix two objects, if the program replaces them all the time.
  The next look is right.
- Attaching brings the program's memory back from swap. Don't attach to a program that is near its memory limit.

## 0.4.1

Speaks protocol 3, as lopan 0.9.0 does.

### Fixed

- **Attaching to a running program works with the x86-64 download.**
  With 0.4.0's it did not: the kernel refused the probes, and you were
  told to run `just caps`, which doesn't help. Update if you attach.
  When a kernel refuses them now, its own words are shown.
- **What you type into a number in the map is what the program gets.**
  600 or -3 typed into a `double` or a `float` wrote another number, and
  1.5 into an `int` too. A field is read by its type now, and what does
  not fit it is refused. A `double` is shown with its point (`600.0`).
- **Attached on arm64, each chunk is by the function that allocated it.**
  It was by another one, further out.
- **OCaml 5.2 to 5.5 are read whole**: 0.4.0 read the young heap of 5.3
  alone, and nothing of 5.5. Of 5.0 and 5.1 the young heap is read.
- A page of an OCaml program could keep heappopotamus busy for ever.
- **Erlang's names are all there**: about one atom in four was missing,
  other ones at each start, and with it a process's registered name.
- A script that starts its program in its place is always told so; on a
  fast machine it could be missed.
- A Ctrl-Z that came while a byte was written is no longer lost.
- A big tree in `shape` is no longer drawn anew at each look when it has
  about 130 chunks.

## 0.4.0

### Moving up from 0.3.3

- **It needs lopan 0.9.0.** Neither works with the older one of the
  other.
- **It is opened with `--with`**: `lopan PROGRAM --with heappopotamus`,
  or a process by its number. A program's arguments come after `--`; in
  `"heap:PROGRAM arg"` they are no longer split off. You can take the
  `remote.heap` lines out of lopan's settings.
- The map now starts by call site: which function allocated what. `g`
  switches to addresses, as before.
- A label says the size first: `big_buffer  2048 KB, 1 chunk`.

### New

- **What a structure is.** Select a chunk or a function, press `g` and
  choose `shape`: the map shows the list, tree, ring or table it is part
  of, drawn as one, and names it ("a chain of 2032").
- **Search finds what is not on the map**: a chunk by its address, by
  an address inside it (one from a crash or a debugger), by its
  address's end; a call site or a region by name.
- **What may be a leak.** A function's name says how many of its chunks
  nothing was found to point to.
- **Three layers**: `memory` (bytes in each box), `age` (what has been
  there longest) and `growing` (what was gained in the last minute).
- **The heaps of the JVM, .NET, Go, Node.js, Erlang and Elixir, and
  PHP**, object by object, with types and fields.
- **Types and fields in C, C++ and Rust**, where there is debug info: a
  chunk's page names each member. Python's objects with their values;
  Haskell's closures with the binding that made them
  (`-finfo-table-map`).
- **Runtimes are plugins**, and you can write one of your own: a C file
  and a spec (`just runtime FILE`). `heappopotamus runtimes` lists them
  and says whether each loads.
- **The threads' stacks**, frame by frame, with the variables in them
  where there is debug info (on arm64 only as far as clang places them
  by the frame pointer; not GCC's).
- **Memory can be changed** from lopan's pager: press `e` on a byte or a
  number. `u` undoes it. It is refused if the bytes have changed, or if
  the chunk is gone.
- .NET and PHP are read as they are shipped, without symbols.

### Faster and smaller

- A million chunks of a running program take 330 MB, down from 1,300,
  and a refresh of them 350 ms, down from 700.
- Installed with Nix, it takes 81 MB, down from 2 GB.

### Fixed

- A program that ended while the map was paused, or without freeing
  anything first, was still shown as running.
- Programs and arguments with spaces in them work.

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
