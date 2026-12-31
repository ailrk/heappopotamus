# heappopotamus

<img src="docs/initial.png" alt="" width="102" align="left">heappopotamus shows a program's heap as a map you can pan and zoom.
Zoomed out you see what the memory is: so many of each type, and how much
they take, or which functions allocated it. Zoom in, down to the chunks
and their bytes. The map follows the program as it runs: new things
appear, freed ones go, and changed bytes light up.

heappopotamus works with [lopan](https://github.com/ailrk/lopan/): lopan
draws the map, heappopotamus tells it what to draw.

![the heap of a small bank program: a box for each function that allocated, lines between them; beside the map the bytes of its accounts, coloured by field, and the values of one account](docs/img/editor.png)

The editor beside the map ([below](#the-editor)) needs lopan 0.10.0 or
newer. The map itself works with 0.9.0.

## Try it

Needs lopan 0.9.0 or newer. Both have to speak the same protocol, 3
today; if they don't, lopan says so and opens nothing.

Download the archive for your system from the
[newest release](https://github.com/ailrk/heappopotamus/releases/latest)
and unpack it, or build it. The download needs glibc 2.39 or newer
(Ubuntu 24.04, Fedora 40, Debian 13) and nothing else; in it the
program is `bin/heappopotamus`, where the commands below say
`dist/heappopotamus`.

Looking at a program you started changes nothing in it.

This page describes the newest source. [CHANGELOG.md](CHANGELOG.md) says
what came with each release.

```sh
nix develop            # with flakes turned on; or: direnv allow
just build             # makes dist/heappopotamus, dist/libheappopotamus.so, dist/toy
just test              # the properties (just props), then end to end, under the sanitizers
```

Open a program in lopan:

```sh
lopan /path/to/program --with dist/heappopotamus                      # start it and show its heap
lopan /path/to/program --with dist/heappopotamus -- arg1 "arg two"    # with arguments, after --
lopan 1234 --with dist/heappopotamus                                  # attach to process 1234 (just caps, below)
lopan host:/path/to/program --with heappopotamus                      # a program on another machine (on its PATH there)
just run                                                              # the toy, in a lopan window
```

`--with` takes a path, or just the name once heappopotamus is on your
`PATH`.

A C, C++ or Rust program built with debug info, and a Haskell, Python,
Java, .NET, Go or Erlang program, open [by type](#by-type). Others open by call
site: each box is a function, with the chunks it allocated (`list_push  62
KB, 2000 chunks`). Some chunks have no known call site, such as those
allocated before you attached. When most are so, the map starts by address,
and the log says so. Press `g` to switch.

The program's output goes to `~/.local/state/heappopotamus/NAME.log`.
When it ends it waits there (with its memory) until you close the map,
so what it leaked is still on it. Closing the map ends the program, and
whatever it started: what a script runs, too, and what it meant to leave
running. A program you attached to runs on.

Open the program itself, not a script that starts it. When a program
starts another in its place (`exec`, as a wrapper script does: `exec
real-program "$@"`), heappopotamus' tap is not carried into the new
one: the log says so, and what the new one gets from `malloc` is not
seen. What a runtime keeps is read all the same (Go, Haskell, the JVM,
.NET, Node.js, Erlang, PHP), so one started through a wrapper, as nix's
are, shows its objects. A page read before the `exec` cannot be written
from: it is of the program that was.

### A program already running

```sh
just caps                           # once after each build: lets heappopotamus attach (asks for your password)
lopan 1234 --with dist/heappopotamus     # attach to process 1234
```

heappopotamus can't load its tap into a program that is already running,
so it attaches with eBPF instead: probes on the `malloc` family of the C
library the program has mapped, for that process only. Then it walks
the heap for the chunks it had before (see below); those stand in a box
`not seen being allocated`, with no call site. Closing the map takes the probes out and
leaves the program running.

**The program stands still while its heap is walked**, once, as you
attach: every thread is stopped, then started again. For a million
chunks of the C library's that is 0.15 to 0.2 s; it grows with the heap,
and a runtime's own heap (Go, the JVM) is walked in that time as well.
The C library's is walked for 0.7 s at most, 10 to 20 million chunks (so
it all stands still for up to 3 s), and as far as there is memory for them;
of what is left out then, the map says at its top how much it is.
Know this before you attach to a server that is at work. What the system
has moved to swap stays there, but for the pages with small chunks: each has
malloc's own notes in it, so they come back once, as you attach, and
heappopotamus says how much that was. `by type`, `shape` and a runtime's own
heap bring back what they read. It stands
still as under a debugger, not as after Ctrl-Z, so its shell notices
nothing and the program stays in the foreground. The same happens, for a
moment, when you change a value. If heappopotamus ends in between, however
that happens, the program goes on. A program that runs under a debugger or
`strace` can't be held a second time: heappopotamus says who has it, and
doesn't attach or write. A wait of the program's own (`epoll_wait`)
may end early with `EINTR`. Programs are written to take that; one that
treats `EINTR` as a fault may give up.

Attaching slows down programs that allocate a lot: each `malloc` and
`free` pair costs about 3 µs while the map is open (190 million pairs a
second before, about 330 thousand attached, on a loop that does nothing
else). Most programs hardly notice; a tight allocation loop runs
hundreds of times slower. Full speed returns when you close the map.
Starting the program from lopan costs far less.

If a program allocates faster than heappopotamus can take it in, events are
lost (`lost` in the statistics). Blocks whose end was among them stay on the
map though they were freed, and the map says so at its top. Open it anew
then. On four x86-64 processors 24 threads that did nothing else lost
none, 48 did; on four arm64 ones 24 did (tried once).

By call site, a program with very many small blocks also costs memory:
heappopotamus can take many times as much as the program at its peak. For a
C program of 96 MB, with 1,500,000 blocks, that was 783 MB (measured once).

End heappopotamus by closing the map, not with `kill -9`: killed while
attached, it took the program with it in 4 of some 1,900 tries (`SIGTRAP`,
on a very busy machine). Closed, never in 700.

Attaching uses uprobe multi links, which came with Linux 6.6 and need
`CAP_BPF` and `CAP_PERFMON`. If they can't be used, it falls back to
perf-event uprobes; from Linux 6.16 those need `CAP_SYS_ADMIN` too.
It was tried by hand on 6.6, 7.2 and 7.3, x86-64, in a virtual machine with
many threads (December 2026); on arm64 in an emulated one, Linux 6.18: C,
C++, Rust, Go, Python, Java, .NET, Haskell, PHP, Erlang and Node.js. That
kernel has memory pages of 4 KB; on arm64 kernels with pages of 16 and
64 KB C and Python were tried. If a kernel refuses the probes though the
rights are there, its own words are shown.

`just caps` gives heappopotamus `CAP_BPF` and `CAP_PERFMON` (for the
probes) and `CAP_SYS_PTRACE` (to read a process that isn't its child).
A build writes a new binary, so run it again after `just build`. For the
download, from where it is unpacked:

```sh
sudo setcap cap_bpf,cap_perfmon,cap_sys_ptrace+ep bin/heappopotamus
```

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
the program (pid 1234)  560 KB, 11503 chunks
  [heap]  292 KB, 11002 chunks                 a region of memory, or a call site (lopan's grain `file`)
    55555556bc00                               a bucket: a range of addresses, aligned on its size
      list_push  24 B  born 0.002s  0x55555556bfb0     a chunk: where it was allocated, its size, when, where
      +000  70 bf 56 55 55 55 00 00  e7 03 00 00 ...   its first 64 bytes
      +010 -> 0x55555556bfd0                           a pointer in it: a link to that chunk
```

- **Boxes are sized by what they show, not by bytes.** A thousand chunks
  of 24 bytes take far more room than one buffer of 2 MB. The names and
  the stats panel give the bytes (`big_buffer  2048 KB`), and the layer
  `memory` colours by them. A call site's or a region's box is never
  less than about a third as wide and a tenth as tall as the biggest one,
  so that its name and its colour can be seen: one with a single chunk is
  mostly empty.
- **Ids**, for lopan's search, `goto` and trail: a chunk is its address
  with `0x` (`0x55555556bfb0`), a bucket its region and range
  (`heap/55555556bc00+400`), a region or call site its name (`heap`,
  `site-list_push`), a mapping `map-` and its first address.
- **Grains**: lopan's `g` picker offers heappopotamus's own: `site`
  (call sites, the first met), `address` (regions of memory) and `shape`
  (a structure, below), and `type` before them where the program's runtime
  can say its types; `lopan PROGRAM --with dist/heappopotamus --grain
  address` starts by address. Switching keeps the
  connection, so an attached program stays attached and nothing learned
  about it is lost.
  With a lopan that knows it, what you had selected is marked in the new one: the
  Accounts by type, then `address`, and you see where they lie. For what a
  runtime moves about it isn't said.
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
- **Buckets** (blocks) hold 32 chunks or fewer when they are new: a
  region's range is halved until each half holds no more. One that is there
  stays until it has more than 64, and two are joined at 16. The one you
  selected or are reading is not cut, up to 1,024 chunks. A bucket keeps its
  place and its name while what is around it changes.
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
  runtime reads on from the chunk as it likes. One change of the map is a
  new moment: by type, of a Node.js program only its heap's pages are
  kept, not each object, so with `g` to another map in a pause its heap is
  read anew, and what is shown from then on is the program as it was at
  that `g`, about: it is read as it runs, as at any look. The stats say so
  until you go on. The program goes on and its events are taken all the
  while; Space again, and all that changed comes at once.
- **A pause that halts the program, too**, if lopan asks for it (a setting
  there, from the release after 0.11 on): every thread of it stands still, as
  under a debugger, and the map and each page are of that very moment. Values
  can be changed meanwhile. It goes on with the next Space, when you close the
  map, if heappopotamus ends in whatever way, and by itself after 30 s in which
  no window asked for anything. What it started runs on. Not halted, and that is
  said: one that another debugger holds, and one with a thread that can't be
  stopped within a second. A second process in the very same memory (`clone`
  with `CLONE_VM`, not a thread) runs on; the log names it. Others may take a halted program for dead:
  connections time out, a watchdog may end it. Some waits (`epoll_wait`,
  `semop`, `sigtimedwait`) end early with `EINTR` when it goes on.
- **Addresses** are the same on every run: the program is started without
  address randomization, as gdb does (`HEAPPOPOTAMUS_ASLR=1` keeps it).
  So a chunk's id, its place on the map and your pins hold across runs.

### Halted when something happens

A program can be halted at what it does with its memory: in the
very call, so that you see who does it and what stood on the map then. Open a
box with `o` and take its tab `halt when`; `e` on a value changes it, `no`
takes it away.

| on | halt when |
|---|---|
| a type or a call site | one more is allocated |
| | more than so many live: the cache that is to have 1000 at most. After that at each new high |
| a chunk | it is freed: before it is |
| the program | a block is freed twice, or one that malloc never gave out |

The program then stands still, the map goes there, and the tab says by which
calls. With lopan up to 0.11 the log says it, and to let it go on you press
Space, wait a second, and press it again.

- Which chunks are a box's is known by the calls that made them, as far as
  such were seen until then. Where one line makes several types of the same
  size, they can't be told apart as they are made; the tab says how many
  don't count for that.
- Where a language frees nothing itself (Java, Go) there is nothing to halt at.
- A program you attached to can be halted, too, on Linux 5.17 or newer. The
  blocks it had before don't count for `more than so many`, as nobody knows who
  made them, and a second free is told only if the first one was seen.
  Not blocks of another allocator than the C library's.
  A call waits for heappopotamus for 20 ms at most, and only 1 ms where many do.
  On a machine that is too busy for that it may go on, and the next one is halted.
  A block that is freed twice in such a call is said in the log, with who freed it
  both times, as the C library mostly ends the program there.
- Meanwhile a `malloc` and a `free` that may be the one looked for wait for
  heappopotamus: 0.8 µs more for the two, on top of 0.2 µs as always; all others
  0.1 µs. (Measured once, with a program that does nothing else.)
  Attached to, where the two take 7 µs as always, it is 14 µs with one thread and
  38 with four; and 0.8 ms with 24 threads on 4 processors, if they do nothing else
  (3 ms where the kernel runs with `preempt=voluntary`, as servers' often do).
  `A block is freed twice` takes about a tenth more, and each `free` 0.7 µs more from
  then on, also when it is no longer asked for, until heappopotamus lets go.

### From there into gdb

heappopotamus finds the moment or the block, and gdb goes on from it: its
lines, its steps, its variables. For a program that you opened with
heappopotamus (not one you attached to; for that there is `gdb -p`), in C,
C++ or Rust. In Python or Java gdb shows the interpreter.

- **From a halt**: the tab `halt when` shows a command, `heappopotamus gdb
  3829831`. Type it into a terminal on the machine where the program runs. gdb stands in the
  call that did it, at your line, and the block is `$block`, with its type.
- **Then step in gdb**: `next` and `step` go on in your own lines, and `continue`
  lets the program run. You don't need Space on the map for that. Until the first step
  the program is still inside its `malloc` or `free`, so a block that is freed is
  still whole; `next` then really frees it. At a block freed twice the C library may end the
  program there.
- **If `continue` or a step seems to hang**, a halt that is still set has halted the program
  again: press Space on the map, or set the halt to `no`.
- **From a chunk**, at any time: its tab `halt when` has the command with its
  address. gdb stops the program wherever it is.
  `watch -l $block->key`, then `continue`, tells who changes that field next.
- The map goes on beside it: press Space if it is paused. Leave gdb and the
  program goes on, also if gdb was killed.
- **Who may attach**: many systems let gdb attach only to a program that it
  started (Ubuntu and Arch do: `/proc/sys/kernel/yama/ptrace_scope` is 1). So
  the program itself lets this one gdb in, at its next `malloc` or `free`, and
  the kernel forgets that when gdb has gone.
- **What that opens**: while a program that you opened with heappopotamus is on
  the map, any other program running as you could have itself let in the same
  way, and then read and change everything in it. It can also keep that open,
  for all your other programs too, until the program on the map ends. Where
  `ptrace_scope` is 1, the system forbids that without heappopotamus; where it
  is 0, they may do so anyway. A program that you attached to is never opened up
  like this.
- A program that allocates nothing for 5 s can't let gdb in, and that is said;
  `sudo heappopotamus gdb PID` goes without. Where `ptrace_scope` is 2, only
  that does; where it is 3, nothing does.
- While gdb has the program, a pause can't halt it, and values can be changed
  on the map only as long as gdb has it stopped.

### Finding a chunk

lopan's search (`/`) also finds what is not on the map yet. Type an
address, with `0x` or without: the chunk at it, or the chunk it is
inside (an address from a crash or a debugger mostly is: the result
says `0x55555555d289 is inside it, at +9`), or the chunks whose address
ends so (`d280`). Or a part of a name: a call site by site, a region by
address. Pick one and the map goes there. It looks through what the map
was last built of, so in a `shape` it finds what the shape has.

### What nothing points to

By call site, a function's name ends with how many of its chunks
nothing was found to point to: `leak_some  46 KB, 1000 chunks  none
pointed to`, or `12 not pointed to (480 B)`; nothing where there is
none. For this every chunk is read whole, and all of the program's
memory that may be written: its variables and its threads' stacks. That
costs by the heap's size (half a second for a million chunks), so it is
asked again only when twenty times what it took has passed, and the
name says how old it is (`, 10 s ago`). The program is not stopped for
it.

It is not "leaked". A pointer is a guess here (a word that is an
address in a chunk), and a register is not read: so a chunk may be held
and read as not, and a stale word on a stack may hold one that is lost.
In one rare case more chunks are held and read as not: while the main
thread waits on a stack that lies within its own, a variable of one of
its functions given to a signal handler or a coroutine. Such a stack is
mostly a mapping or from `malloc`, and then this doesn't happen.
Chunks lost together are counted only where nothing points: a dropped
list or tree at its head, and what only a lost chunk points to not at
all; two lost chunks that point to each other are counted at neither.
With mimalloc and tcmalloc it finds almost none: they link freed
blocks inside the blocks, and those old links count as pointers.
So the number is the least, not all of it. A pointer kept in another
form (xor'd, a tag in its high bits, an index) holds a chunk that reads
as not pointed to. A small number that doesn't grow may be chance. If not all memory
could be read (a mapping over 4 GB), nothing is said but that. Chunks of
a runtime that collects (GHC, Go, the JVM) are left out.

### Layers

lopan's panel offers four layers of heappopotamus's own (one at a
time). Each box has its own value; the program's box has none, as all
the map is in it.

- **memory**: how many bytes a box holds. A box is as big as its chunks
  are many, so its size can't say this: a buffer of 2 MB is one small
  box, and here the darkest. A chunk's value is its size, any other
  box's the sum of what is in it, to one digit (a colour goes by the
  rank among the different values there are).
- **age**: how long its memory has been there; the strongest was
  allocated first. Of a box of several chunks, the middle one's. What
  was found and not seen allocated counts as the oldest. It tells what
  has been there longest; it cannot tell a leak from what is kept on
  purpose.
- **spread**: how loose a box's chunks lie: the cache lines they are on, for a
  hundred that would do if they lay side by side. A box's card says it in words:
  `On 38 cache lines, 16 would do side by side: 2.4 times as many.` In `shape`,
  of a hundred steps along the structure, how many lead to another page
  (`24 steps, 21 of them to another page`), from the pointer to where the block
  it leads to begins; its links are of two kinds, `to the same page` and `to
  another page`, and either can be turned off. Whether that costs time depends
  on what the program reads one after another. By type it is there for C, C++
  and Rust alone: for Haskell, Python, Java and the other languages not yet, nor
  by call site where the call sites are read from the types, as Haskell's and
  Python's. The layer isn't offered there. In a call site of more than a
  thousand blocks, a block is coloured once you zoom into it.
- **growing**: the bytes a call site or a region gained over the last
  minute and did not give back (over the time watched, in the first
  minute; nothing in the first five seconds). What stood still, shrank,
  or goes up and down has no colour, nor what gained less than a
  four-hundredth of what it holds (and less than 64 KB). A gain counts only
  if it is more than the site ever fell by in that minute: so a slow
  leak under a big swing isn't seen, and a swing slower than a minute
  looks like growth until it falls. Inside one that grew, a bucket and
  a chunk are coloured by what was allocated in that time: where it
  grows. Inside one that did not, nothing: what is new there is no
  growth, and the change marks tell it.
- **copies**: of a hundred bytes, how many are in chunks that are copies
  of another: as big, and the same byte for byte. The first of each
  content is no copy, so the boxes' numbers add up. A call site's card
  says it in words: `127,994 of its 200,911 chunks are copies of
  another: 10222 KB of 27 MB, 36 %.` Chunks of zeros alone are no
  copies; they are said beside: not filled yet, or never. A pointer
  counts as its bytes, so two structures alike aren't copies if they
  point to different chunks. It is there by call site and by address,
  and counted when the heap is read for what nothing points to, so it
  may be some seconds old, and says so; one the program writes to just
  then may be told as what it was for a moment. In a program you
  attached to, chunks that were there before are known only as big as
  malloc made them, and what stands behind a text differs: there may be
  more copies, and the card says that, too. What a runtime keeps in a
  heap of its own (GHC, Go, the JVM, Python's small objects) isn't
  counted. In a call site of more than a thousand blocks, a block is
  coloured once you zoom into it. Which texts are there often, and what
  their copies take, the tab `texts` says.

### What a running program had before

Events say only what happens from the moment the probes are in, so for
the chunks before that heappopotamus reads the heap as glibc's malloc
left it: each chunk starts with a header giving its size, so a heap can
be walked header to header, and a chunk is in use when the next one's
header says so. Chunks malloc keeps aside to give out again (its tcache)
still look in use; glibc marks each with the same random key, which
gives them away. If the program runs with a glibc older than 2.32, they
can't be told apart and are shown as in use. glibc 2.43 and later has no
fastbins; for older ones the main arena is found by its pointer to the
heap's top, and its fastbins are taken out too. Big chunks are found by
their own mappings.

`heappopotamus walkcheck PROG` tests this: it starts PROG with the tap,
walks its heap, and compares. On the toy, every one of the tap's 11,477
chunks is found, and the walk finds 7 more: what was allocated before
the tap was loaded.

### All texts

`o` on the program's own box shows every text of 8 letters or more in its
memory: how often it stands there, what the copies take, the most first, and from
whom the first one is: the function that got the chunk, a stack, a library's data
(`others`: not all copies are of the same). Beside one is how many are whose, its
places, each with what it is in, and all of the text. `freed` is said only where
malloc's own headers say it, too; what can't be told is `not known`.
That is what is in memory, so also what was let go and not written over yet,
and passwords and keys if the program has some: mind who sees your window.
Nothing of it is kept or written anywhere. It is read when you open the tab,
and anew from time to time while you look: a gigabyte takes some seconds, or
three quarters of a minute if nearly all of it is different texts. The map goes
on meanwhile. Not for a program you attached to.

### A word in its memory

Type a word or a number in the search (`/`): the last row, `"word" in all of its
memory`, leads to the program's own box, and `o` there opens the tab `found`: a row
for each place, with what stands around it and what it is in, the freed ones
last once all is read; above them how many are whose; beside a place the
whole text and the way to the chunk. By type it is in an object,
`Account.number, 32 B, +16`, and beside it stands who holds that (not in Erlang,
OCaml and PHP). `Order` finds just that, `order` also
`ORDER`. A whole number is looked for as an integer and as a float, in 4 and in 8
bytes. Pairs of hexadecimal digits, `de ad be ef`, are looked for as bytes and, as
they may be meant so, as text: one part of the page under the other. An address of
the program's, `0x55555555a650`, shows every place that holds that very value, in
chunks, stacks and variables; one that points into the middle isn't found by it.
While you look, the page is read anew now and then, and changes once all is read.
It is read as the texts above are, and what you typed is in no file and in
no box's id.

### By type

A **C program built with debug info** (`cc -g`) opens by type: its structs, in
the file that declares each, how many there are, what points to what and who
holds one. `o` on a type has the bytes, the values and the fields of all its
chunks, to be changed there. What nobody says the type of stands under
`type not known`, by the function that made it. Without debug info, or with
`g` and `site`, the map is by call site. Debug info in a file of its own, as a
distribution's debug packages have it, is read as gdb finds it: by the
program's build id in `/usr/lib/debug`, or beside the program by the name it
gives (`.gnu_debuglink`), if it is of the very same build. Nothing is fetched.

So does a **C++ or a Rust program** with debug info (for Rust a release build
with `debug = true`): its types, those in its containers too, and their
values, which are only to look at. [CHANGELOG.md](CHANGELOG.md) says which
compilers were tried and what isn't read.

In a language with a runtime, who allocated says little: it is always the
runtime. Where the runtime can say what its heap is made of (Haskell,
Python 3.12 to 3.14, Java, .NET 8 to 10, Go from 1.22, Node.js 22, 24 and 26,
and Erlang and Elixir on OTP 27 and 28), the map opens by type:

![a Haskell program by type: its module Main with Node, Account and Lazy, how many of each and how big; beside it what is not computed yet, the libraries' own, Haskell's own](docs/img/hs-types.png)

- the program's own modules, a box each, and in them their types:
  `Node  x40,000  1.2 MB`;
- `not computed yet`: what was put off until somebody needs it, by the
  place in the source that made it, if the program was built with that
  (GHC: `-finfo-table-map`);
- the libraries' types in one box, by module; the runtime's own in
  another, with the room it keeps and what is just made; and what is not the
  runtime's in a third: the program's file and libraries, and what C code
  got from malloc. They are closed until you go into them, or find something
  in them (`/`).

By call site (`g`, `site`) a Haskell or a Python program has the same modules, and
in them the lines of the source that made what is there. A Haskell program knows
them if it is built with `-finfo-table-map -fdistinct-constructor-tables`, a
Python one if it is started with `PYTHONTRACEMALLOC=10`; without that a module
has one box, which says so. Something stands in the module of its type, also if a
line of another module made it: that is known of every program. A line opens on
its objects, as bytes and as values, as a type does; its tab `made` counts
what it made and shows the source around it. What C code got from malloc is beside
them, by the function that asked for it.

The counts are of what outlived a garbage collection. What was made since
is said apart, as some of it nobody uses any more; the layer `growing`
leaves it out, and the room the runtime keeps, and what gained less than
64 KB in the last minute. The lines say which types
point to which.

Reading a heap by type takes a while (seconds, for a million objects), so it is
done again only when ten times as long has passed. When what you see is five
seconds old or more, the program's box says so, and the window's panel:
`as it was 12 s ago`. In a Haskell program with millions of objects that
collects its whole heap all the time, a count can be half a minute old or more,
as a reading that such a collection runs into is thrown away.

A C, C++ or Rust program that ends is read once more, with all its threads
standing still: then the map shows just what was never freed. A language with
a runtime may clear its heap up as it ends, so there the last whole reading
stays, `as it was 3 s before it ended`. So it does for a program that is killed
or calls `_exit`, and for one you attached to: nothing of it is left to read.

**Java**: the program's own are the classes from a folder, from the jar it
was started with, and from jars named after that one (`shop.jar`,
`shop-core.jar`); those of other jars are libraries'. What is new counts as
in use if a thread, a class or something older leads to it. Read are the
heaps of HotSpot (OpenJDK and what is built from it) 17, 21, 25 and 27 with the
collectors G1, Serial and Parallel, where every class comes out as the JVM's
own `jcmd PID GC.class_histogram -all` has it; and Shenandoah's, which moves
objects while the program runs, so that `growing` can be wrong for a look.
ZGC's isn't: such a program is shown by call site, and by type the map says
why. A heap over 512 MB is counted without its
lines, its values and what is new but in use. What only native code holds
counts as just made.

**Node.js**: the program's own are the classes and functions from files
outside of `node_modules`, or, of a tool started from there, its package's. A
plain object has no name and is called by its fields: `{what, n}`. It is the
program's if such a one is written in its files. Functions stand together
for each file, but for those the program has made ten or more of, such as a
callback for each request: they have a box of their own, and beside one stand the variables it
keeps. What an object keeps apart, such as an array's items, is counted with
it. Old objects that nothing leads to any more, such as what a cache has thrown
out, are told apart with what was just made, where there are twenty or more of
a type.

**Go near a type, and each of its objects has a box of its own**, with what it
says of itself. An object keeps its box and its place for as long as it is
there, also where a collector moves it in memory; when it doesn't, stands below.
New ones light up; one that is gone leaves its place empty for a look. A click
chooses one: its page has its fields and who holds it.

- An object that was moved is known again by a value that only it has (a number,
  a name). Of those that say just the same nobody can tell which is which, and
  you don't see it. Where it can't be told whether one is new or was changed, it
  isn't lit, and the type's box says of how many that is so.
- In C, C++ and Rust an element of an array is its place: `particles[7]` keeps its
  box whatever is written there, until the array's memory is freed or moved.
- Where nothing moves and a block's birth isn't known (Python; what a C program
  had before you attached), an object can be told only by its values. If most of
  those that are its own change all the time, as a position does, it keeps its
  box, and its page says that it can't be told whether it is still the same one.
  If they change in only a few objects at a time, those get new boxes.
- It can still be wrong in rare cases: where one goes and another comes that has
  the same number by chance.
- Up to 5,000 objects have a box each. A type with more opens into groups of
  1,000, and a group into its objects. Where a collector moves objects, a group
  is only the first thousand in memory, the second, and so on: after a collection
  others are in it.
- C, C++, Rust, Python, Haskell, Java, .NET, Go, Erlang and Node.js have
  them. OCaml and PHP have no map by type yet, so no boxes; nor has the map by call site.

`o` on a type opens the bytes of its objects, a hundred on a page: over each
its name, its address, its size and what it says of itself, and each field on
a tone of its own. Beside them is the object one stands on: its fields; who
holds it, and by which field; where in the source what is put off was made. A
field lights with its bytes. The tab `values` has the same objects as a
table, the fields as columns, to see one field of them all.

A click in the bytes or the table chooses and never leads away; the links are
beside. Follow one, and that object gets a box of its own in its type's, for
as long as you are with it. So one gets from a thunk that piles up to the
`Session` that keeps it.

`source` says where in the program such objects are made, how many at each
place, and shows the line, if the file is on this machine. Where the program
doesn't keep who made an object, it says what would make it do so, and
`may be made at` the lines that make such ones.

In Haskell a record's fields have their names, `userAgent`, and a record
unpacked into another has its own: `from.px`. An object doesn't keep them;
they are read out of the program's own code, from the function GHC makes for
each field. So it needs a program with its symbols (not stripped), and GHC
9.8 or newer, or an older one with `DuplicateRecordFields`. Fields without a
name are 1, 2, 3, as they lie in memory: where there is none in the source,
where the code doesn't say it for certain (a GADT with several constructors),
or where the linker left the function out.

This is to look at, not to change: a collector moves the objects as you
read. One that has moved is found again by what is in it; if it is gone,
or several say the same, the page says so. The tab `type` has how many
there are, and which types point to it.

A type of yours is often small, and what it holds is not: strings, lists,
maps, all types of the libraries. `Session  x860  121 KB, holds 372 KB`
says how much of those is there through it. It is an estimate: how many
pointers go from one type to another is known, not which object holds
which. (In Python it is no estimate: each object is followed to what it
points to, and counted once, with the nearest of yours.) The size of a box and the layer `growing` go by the two together,
so what grows leads to your type and not to a string.

If you have many modules, those with less than 16 KB stand together in one
closed box.

The first line says how much memory the program has, as `top` does, and
what it is made of. The boxes add up to it, with one for what is not known.

In Python a type is yours if its class is in your script, or in a module
that neither came with Python nor was installed. If the program itself was
installed (`yt-dlp`), it is the package its script calls. A list's items
and a dict's table are counted with the list and the dict. There are no
dead objects among them: Python lets go of what nobody uses at once, but
for what points to itself in a circle.

Go says the type of few objects: of those over 512 bytes that hold pointers.
The others are told by what points to them: a field, a slice, an interface,
a map, a closure each say what they lead to. Each is checked against its size and
against the bits that tell Go's collector where pointers are. Most of what is
in use gets its type so: 94 to 97 % in a web service, 98 to 99 % in Go's own compiler
at work. What
only a goroutine's stack leads to, and is small, gets none, and is said as not
known: where thousands of goroutines each hold
their own, that can be much of it. Yours is what is in `main` or in the module you built. What nothing
leads to any more, and no collection has taken yet, is said apart as well.
A map is one thing with its entries, and shows them. What holds an object may be
a variable, or `the stack of goroutine 19`. A heap of millions of objects is read at once
(again, if a collection came in between) and worked through in some looks; the copy takes no more than a quarter of the memory
your machine has left. The program needs its symbols (no `-ldflags=-s`); without
debug info (`-w`) less is found. Tried with Go 1.26 and 1.27; before 1.22 the map opens
by call site.

**Erlang and Elixir**: the boxes are the processes, by the name each is
registered under or the function it was started with, and beside them the ETS
tables. In each are its terms (`%User{}`, `{person,_,_,_}`), and the messages
waiting for it. Large binaries stand with the process that keeps them.

`g` goes to the other grains and back.

### The editor

Select a box and press `o`: its bytes open beside the map, a page at a
time, and the line at the foot says what is under the cursor. What follows
needs lopan 0.10.0 or newer.

A panel stands beside the bytes. Its parts are tabs, and speak of the byte
the cursor is on:

- `fields`: the struct it is in, a table of its fields: name, offset, size,
  type and value. A struct, a union or an array in it is a row that opens,
  and so is a pointer: under it stands what it leads to, one step. Of an
  array of structs it is the element the cursor is in. A long array opens in
  parts of a hundred.
- `read as`: what the bytes may be, the likeliest first: a number, a text, a
  time, a pointer. They are read from the cursor, and from the beginning of
  the 8 bytes it is in, so a click into the middle of a `double` finds it.
  What they can hardly be is left out.
  Below stands "read as a type": where the type isn't known, or was guessed
  wrongly, `e` on "this chunk" or "all of this call site", then a type of
  the program by its name, its beginning, or its number in the list of those
  that fit. The bytes are shown by it from then on, as your choice; `-` or
  `u` takes it back. It holds while the map is open, and writes nothing.
- `source`: where the struct is declared, from your source file; the line
  that allocated the chunk, and the calls that led there.
- `pointers`: which chunks point to it, looked for among those on screen,
  and where it points.

A block, a region or a call site opens too. Its chunks' bytes follow one
another by address, each under a line that names it, and the panel is
that of the chunk the cursor is in. A second tab, `values`, has them as
tables: one for each type, with a row for each chunk and a column for each
field. A chunk of no known type has its size, who allocated it and how it
begins. The tables have 100 chunks a page, 16 elements of an array and 24
fields; the panel has the rest.

`e` changes the value under the cursor, in the bytes or in the panel: a
number, text, or an enum by its name. A value that does not fit is
refused, with a message. `u` puts the old bytes back.

What malloc gave out can be changed, and the program's variables: of a
chunk heappopotamus sees when it is freed and another comes in its place.
Not the heap of Haskell, Java, .NET, Node.js, OCaml or Erlang, whose
collectors move objects while you read, nor Go's, PHP's or a thread's
stack, where another may take the place unseen: the value would go to
where the object was, or into another. Nor what Python's own allocator gave
out, unless it is probed (`just caps`), what malloc gave out unseen (behind
a wrapper script), or memory a program maps for itself. The page says so.

The source lines are read from the path the program's debug info names, only if
that is a plain file whose name ends as a source's does (`.c`, `.rs`,
`.go`...). They are then on your screen for whoever sees it.

The panel needs debug info (`cc -g`). Without it, the bytes from the
cursor on are read as numbers of each size, and the panel says that the
type is not known. A source file that is gone, or newer than the program,
is told too. Where the compiler built a library's function into yours, the
line is the library's (`boxed.rs:290`); your own line is under it. A bit field is named but not read.

`heappopotamus index --fields NAME PROG` prints this for the chunks
named `NAME`, without a window.

### A structure's shape

Lists, trees and tables are made of many chunks that point to each
other. To see one as a whole, select any chunk in it and press `g`, then
`3`. The map then shows only that structure.

You can also select a box: a function, a bucket, a region or the whole
program. The map then shows every structure its chunks are part of. With
nothing selected, it shows them all.

A structure is the chunks of one call site that lead to the one you
selected, and everything those point to. What holds it (the variable or
struct with the list's head) is not part of it: select that struct to
see all it holds.

The chunk where a structure begins is marked `(head)`, or `(root)` for a
tree, and so is its bucket.

To look at another structure, go back to `site` or `address`, select it,
and choose `shape` again. The shape is traced again at every look, so it
grows and shrinks with the program.

Each function's box says what its chunks make and what they point to;
`+8` is where in the chunk the pointer is:

```
item_new   117 KB, 5000 chunks   a chain of 5000 by +0; +8 -> name_new
leaf_new   23 KB, 1023 chunks    a tree of 1023 by +8, +16, 10 deep
both_new   2400 B, 100 chunks    a chain of 100 by +0, back by +8
table_new  2048 B, 1 chunk       200 words -> cell_new
list_push  65 KB, 4018 chunks    a chain of 2009 by +0; +16 -> others of its site
loop_new   320 B, 20 chunks      5 rings of 4 by +0
odd_new    2400 B, 100 chunks    a chain of 100 by +0; +16 -> leaf_new (1 of 100)
```

A list reads like text: its nodes run down a box, and the boxes from
left to right, line after line. Each node is followed by what it holds.
A tree is drawn as a tree, with its root at the top. Many small
structures from one function are stacked in bands. A table's lists each
hang from their slot. A list or table that grows doesn't move the
others.

What it can't do:

- Structures inside one chunk, such as a vector of structs, are not seen.
- Links that aren't plain addresses, such as indexes and tagged
  pointers, are not seen.
- A number that happens to be an address is taken for a link. A link
  that only a few chunks of a function have is shown with how few
  (`1 of 100`), and is no part of the shape.
- Chunks without a known call site all count as one kind.
- A structure that fits no name (a skip list) gets none: its chunks are
  said to be linked, some reached more than once.
- Only the first 64 KB of each chunk is read, and at most 200,000 chunks
  are followed. The map says so when it stops there, and keeps the chunk
  you selected on it.
- In a dense graph some links are left out, and the start of a structure
  may be wrong. The map says so.

#### How a shape is found

For those who work on the code (`src/heap_shape.c`).

It is found in two steps. First back, among the chunks of the same call
site: those that lead to the chunk selected (the list's nodes before it,
the tree's above it). Then on from all of those: every word that is an
address in another chunk is followed, and so on from each chunk found,
until nothing new turns up.

No types are needed. A chunk's kind is its call site. Pointers between
chunks of one site are its own shape, and each is one of three things.
It leads on: one such makes chains and rings, several make trees. Or it
is a way back (a list's `prev`, a tree's `parent`): the fewest links are
taken as ways back that leave the rest chains, trees or rings, each
pointing to a chunk above its own; so a tree is a tree whether or not
its nodes name their parent, and whatever its children are (left and
right, or a first child and its siblings). Or it is to what the
structure holds: chunks that point no further (a node's name, got by
`strdup` in the same function), not counted in the shape. Each structure
is counted by itself. Many pointers at many places are a table. If no
choice of ways back fits, no shape is named.

A tree's boxes are pieces of the tree (a node and all under it if they
are few, else the top levels of that), each node over the middle of what
is under it. A chain's boxes are in cells of one size, filled from the
end the chain does not grow at. A table's chains are each in the cell of
the word of the table they hang from.

The links that make the structures (a chain's to the next node, a
tree's to its children) are in the index as edges of type `shape`,
between the chunks where they are shown and between their buckets where
not, and the map asks the window to draw them all (lopan's `all-links`:
an attribute of the root, so it holds at this grain only).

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
  how many, and its address (`tree_insert  x21  555555585c10`); lopan
  asks nothing for it
- closer (two and a half times as big as lopan opens a box): its chunks,
  as boxes with their call sites, still without text
- close enough to read: the chunks' lines. Their text, colours and
  change marks come with the update that shows them (`t` records), so
  lopan asks for none of them; on a slow link, each would be a round
  trip on lopan's window thread

Measured on the toy at about 10^4 and 10^5 chunks:

| | 10^4 chunks | 10^5 chunks |
|---|---|---|
| everything shown | 84 ms, 3.3 MB | 884 ms, 34 MB |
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
| **Go** | its heap walked at each refresh: every object a chunk, named by its type where that is known; its other mappings named as Go names them (its stacks, the collector's) | all of it |
| **OCaml 5** | its heap walked each look: the minor heap's live blocks (the young) and the major heap's pools, each block by its tag (records and variants by tag and fields, strings with their text, closures by their code: `Closure camlToy.fun_1006`, custom blocks by their ops); big blocks among malloc's; of a 5.0 or 5.1 program stripped of its symbols (`strip`) only some pools, and the map says so; 5.0 is read by its source, not tried | all of it |
| **JVM** (HotSpot) | the Java heap and the code heaps as regions; the Java heap's pages tell it object by object, each by its class, its fields by name and value (with the G1 collector); in the stats panel the heap's use and the classes that take the most of it, asked of the JVM by a helper (`helpers/jvm`, with its own `jcmd`) | all of it |
| **.NET** (CoreCLR) | its GC heap read from the inside: each object by its type, its fields by name. By address it is some boxes called `.NET GC heap`, tiny beside malloc's: search finds them | all of it |
| **Node.js** (V8) | its heap walked page by page: each object by its constructor's name, its properties by name and value | all of it |
| **Erlang and Elixir** (the BEAM) | each process's heap (young and old) a chunk, by its pid and registered name; its terms as Erlang prints them | all of it |
| **PHP** (Zend) | its heap walked by its chunks and pages: objects by their class, arrays with their keys | all of it |
| **tcmalloc**, **TBB**, **musl** (not tried yet) | probes on their functions (musl's in a static program too) | not seen |
| **Rust** | through glibc's malloc; if the program chose another allocator, probes on Rust's (`__rust_alloc`, mangled or not), whatever is underneath | glibc's malloc |
| **GLib** (not tried yet) | `g_malloc` and its kin left out of call sites (the program's own show); `g_slice` blocks probed | the call sites |

A program that uses one of these is started with probes in place of the
tap (it waits before running while they are put in, so nothing is
missed); `HEAPPOPOTAMUS_PROBES=0` starts it with the tap anyway, `=1`
always with probes.

Runtimes that need reading from the inside (`describe NAME` in a spec) are
plugins, one each: `runtimes/NAME.c`, built as `NAME.so` (GHC, OCaml,
Python, Go, the JVM, .NET, Node, Erlang and Elixir (the BEAM), PHP), loaded the first time a program's spec names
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

What a language's own library knows of itself, a `std::map` or a Rust `Vec`, is a
plugin, too, for programs whose types come from debug info: `languages/NAME/`,
built as `lang/NAME.so` in the same directories (C++, Go, Rust). It is
found by the language each part of a program says it is written in
(`DW_AT_language`). Without it the program is read all the same: a list is a
struct with its members, and the map says that the plugin is missing. What
one may ask and answer is in `src/heap_lang.h`; `just language FOLDER` builds one.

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

In [the editor](#the-editor) the cursor says what the bytes under it are,
field by field:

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
  (`{person,<<"ann">>,30,#{id => 1}}`), its stack. By type (OTP 27 and 28):
  what is in use of each process, found from its stack, its dictionary and its
  messages as the collector finds it, in a box by its registered name or the
  function it was started with; the ETS tables; the large binaries, by who
  keeps them and how much of them they use. Of a process that never rests for a
  moment only its size is told. A tuple of three or more is called by its
  first atom, as a record is or a type of Gleam's (no Gleam program tried yet); of pairs only the number is
  told;
- PHP (the Zend engine): its heap walked by its chunks and pages (no
  probes), objects by their class and their properties' names, arrays
  with their keys, strings, references;
- the threads' stacks: each a region of its own, first on the map, each
  frame a chunk named by its function; its page says its variables by
  name (from the debug info), its caller's frame pointer, where it
  returns to. A thread is read where it waits in a system call; frames
  are followed by their frame pointers (`-fno-omit-frame-pointer`). So
  are the call sites of an attached or probed program. Where a library
  on the way keeps none, they may end there (Rust's own, as some build
  it), or the function that called it is left out and its caller is
  named instead: C++'s `new`, as some build it, so that a C++
  program's chunks may stand under the wrong function. By type, the
  one C++ program tried so was right, and so are the call sites of a
  program that heappopotamus opened and needn't probe. On arm64 some
  variables in clang's frames are not placed: those it counts from the
  stack pointer.

## How it works

1. The program runs with a small library, `libheappopotamus.so`
   (`LD_PRELOAD`), which writes each `malloc`, `free` and `realloc`
   into a ring in shared memory.
2. `heappopotamus serve` reads the ring on a thread of its own, and
   keeps the live chunks by address, with their stacks.
3. It reads the chunks' bytes from the program (`process_vm_readv`),
   and its regions from `/proc/PID/maps`.
4. From these it builds the map: every box with its place, text and
   colour, and what has changed.
5. lopan's window asks for the map over lopan's remote protocol, on
   stdin and stdout.

- **The tap** (`src/tap.c`) stands in for the malloc family and writes
  each call into the ring (`src/tap.h`): an atomic add takes a slot, a
  sequence number says it is written. A free is written before the memory
  goes back and an allocation after it came out, so an address is always
  freed in the ring before it is given out again, whichever threads did
  it. The memory still comes from glibc (`__libc_malloc`...). Each call
  keeps up to 12 return addresses: the way from one to the next is worked
  out once for each place in the code (`src/tap_walk.c`), and where that
  isn't simple, `backtrace` finds them. `HEAPPOPOTAMUS_FRAMES=0` keeps
  only the caller, for next to nothing.
  It stands in for `mmap`, `munmap`, `mremap`, `brk` and `sbrk` too: what
  the program maps itself. malloc's own calls of them stay inside the C
  library and never reach the tap, so they are not counted twice.
- **The probes** (`src/heap_bpf.bpf.c`) do the same for a running
  program: uprobes on the malloc family (with `valloc` and `pvalloc`) and
  on `mmap`, `munmap`, `mremap`, `brk` and `sbrk`. Those last see malloc's
  calls as well, so a call made from inside the C library is let be.
  Who called is what the kernel finds by the frame pointers. Where a
  function keeps none (libstdc++'s `operator new` may be one), the
  program's unwind tables and the top of the stack say who is missing
  there (`src/heap_callers.c`). A list ends where that can't be told for
  sure; what is read of the stack is not kept.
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
  the page showed, and answers with the write that undoes it. `is` and
  `where` (`src/heap_links.c`) are for a second map beside this one, of the
  code for example: which lines a box's chunks come from, and which boxes
  have chunks from some lines; `paths` lists the files the debug info
  names. The lines are looked up when asked for, not at a look. A bucket's hash
  covers its text and its change marks, so lopan asks again exactly when
  either changed.

## Releases

The version is in `VERSION`. Between releases `heappopotamus version`
says it with the commit it was built from (`0.4.1+a1b2c3d`). What
changed is in `CHANGELOG.md`, under "Unreleased" until it goes out.
`just release 0.3.0` makes that part of the changelog 0.3.0's, writes
`VERSION`, commits and tags `v0.3.0`; pushing the tag (`git push
origin v0.3.0`) builds Linux binaries for x86_64 and arm64 (Ubuntu
24.04; libbpf, libelf, zlib and zstd linked in, so they need glibc
2.39 or newer and nothing else), tests them, and puts them on a GitHub
release with that part of the changelog. With nix, `nix run
github:ailrk/heappopotamus` needs none of it.

CI (`.github/workflows/ci.yml`) checks every push: the format, `nix build`
and the flake's tests on x86_64 and aarch64, the tests with the sanitizers, the
tests with GHC, OCaml, a JDK, PHP and Erlang (`tools/runtimes.sh`) on
x86_64 and arm64, and a
plain Ubuntu build, the one releases use.

## Code

`just compdb` writes `compile_commands.json`, for a language server (clangd).

```
src/
  base_*, os.h, os_*   lopan's base and OS layer, copied as they are (keep them so)
  tap.h, tap.c         the tap and its ring
  tap_walk.c           who called: the return addresses of an allocation
  heap.h               an overview of the rest
  heap_proc.c          the program: starting it, its mappings, its memory, its symbols
  heap_model.c         the live chunks
  heap_look.c          a look at the program: what was there, as plain values (the only place that asks it)
  heap_hold.c          a page made of many readings that shows one moment of the program
  heap_halt.c          the program held, every thread of it, until it is let go
  heap_gdb.c           from the map into gdb: the command, and who is let in (heap_gdb.gdb: what gdb does first)
  heap_folders.c       which folders a program belongs to, for lopan's list of agents
  heap_running.c       which programs run that could be attached to, for lopan's new tab
  heap_memory.c        the program's bytes, from wherever they come: as it runs, or kept for a pause
  heap_types.c         the map by type (the grain `type`), as a runtime says it
                       (docs/by-type.md: what one has to answer)
  heap_objects.c       near a type: a box for each of its objects, and where it stands
  heap_same.c          which object is which from one look to the next, though a collector moved them
  heap_shape.c         the structure a chunk is in: a look of the chunks it reaches (the grain `shape`)
  heap_order.c         where a shape's chunks are drawn: chains, trees, bands, a table's cells
  heap_copies.c        which chunks have the very same content, counted from the bytes heap_held.c reads
  heap_held.c          which chunks something points to, asked of all the program's memory
  heap_map.c           the map of a look, in lopan's format (heap_map.h: what its files share; heap_build.h: those that build it)
  heap_groups.c        its chunks in groups, and a group's cut into buckets by address
  heap_text.c          a chunk's text on it, what changed there, how many lines it has
  heap_flow.c          where the boxes are
  heap_shown.c         which buckets a view opens
  heap_layers.c        what it says of each box beside its size: growing, copies, how tight it lies
  heap_page.c          a chunk's pages: its bytes, and what each field is (heap_page.h: what the files of the pages share)
  heap_pen.c           a page as it is written: lines, colours, links, tables
  heap_page_panel.c    the editor's panel beside the bytes
  heap_page_read.c     bytes of no known type, as what they may be
  heap_page_values.c   a box's chunks as tables
  heap_page_types.c    a type's page, and its objects as a table or as bytes
  heap_page_object.c   one object, whole, and what holds it
  heap_page_search.c   the texts in memory, and what was looked for
  heap_page_source.c   lines of the program's source, and where it was halted
  heap_page_write.c    a value written into the program
  heap_out.c           the output buffer all of it is written through
  heap_names.c         a function's name as people read it: C++ and Rust demangled
  heap_walk.c          the chunks a running program already had, read from its heap
  heap_when.c          conditions on what is allocated and freed, judged event by event
  heap_halts.c         what the program is to be halted at, as it is set on the map
  heap_bpf.bpf.c       the probes (eBPF) for attaching to a running program
  heap_bpf.c           putting them in, and taking their events
  heap_alloc.c         the allocators' specs, and which a program has
  heap_runtime.c       the runtimes' plugins: found and loaded by name, and what they share (heap_rt.h)
  arch.h, arch.c       what differs by the machine, asked here and nowhere else
  arch_x86_64.c, arch_arm64.c   each machine's answers, both compiled on both
  arch_*.bpf.h         the same for the probes, one of them in each build
  arch_*.tap.h         and for the tap
  heap_dwarf.c         debug info (DWARF 4, 5): a chunk's type, its members
  heap_lang.c          the languages' plugins: which there are, and what they may ask (heap_lang.h)
  heap_lines.c         debug info's line numbers (DWARF 2 to 5): the file and line of an address
  heap_callers.c       who made a call that a probe saw, also through functions without frame pointers
  heap_unwind.c        unwind tables (.eh_frame): where in its frame a function has saved a register
  heap_helper.c        helpers: programs of yours a spec runs
  heap_serve.c         lopan's remote protocol
  main.c               the `heappopotamus` command
runtimes/              one runtime each, a plugin (ghc.c, ocaml.c, python.c, go.c, jvm.c, dotnet.c, node.c, beam.c, php.c, stack.c), each built as NAME.so
languages/             what a language's own library knows of itself, by debug info: cpp/, go/, rust/, each built as lang/NAME.so (src/heap_lang.h)
allocators/            the allocators' specs
toys/                  programs with a heap worth looking at: toy.c, toy.cpp, toy.py, stack.c, hs/, ml/, java/, dotnet/, go/, node/, erlang/, php/
tests/run.sh           end to end; LOPAN_APP=path/to/lopan-app also opens the map in lopan;
                       after `just caps`, attaching too
tests/props.c          what must hold of the map whatever was seen, on made-up worlds (`just props`)
tests/same.py          two builds asked the same say the same (`just same REV`: for code moved, not changed)
tools/embed.c          a file as a C array (the probes, into the binary)
```

## Known limitations

- The map shows what points to a chunk only when the chunk that points
  is shown too (its bucket open, and near enough to be read): a
  pointer is found by reading the chunk it is in, and only chunks in
  sight are read. No "used by" doesn't mean that nothing holds it.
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
- A program that another starts in its place (`exec`: nix's Python with
  packages, a script) is followed if it is started by `execve`, `execv` or
  `execvp`, as shells and wrappers do. One started by `execl`, `execvpe`,
  `fexecve` or a system call of the program's own isn't, nor one the tap can't
  load into: the map says so. Attach to it while it runs.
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
- In a program that replaces its objects all the time, what you open by
  address or by call site can once in a while show two objects as one: the
  number of one, and under it what belongs to the one that took its place.
  The next look is right. With 2,000 objects replaced a second it was 3 of
  some 4,300 pages, with 200 none. By type, Python's rows are of one moment,
  but two things aren't: a value opened whole, two steps down or more (at
  most 1 in 200), and which place in a list `held by` names (at most 1 in
  65).
- Attached, `by type`, `shape` and a runtime's own heap (Go, the JVM) bring back
  what they read of what the system had moved to swap, at later looks too; by
  call site only pages with small chunks come back, once. A program near a
  memory limit of its own can be slowed down by that, or ended by the system.
  Don't attach to one then.
