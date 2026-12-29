# A runtime's heap by type: what to answer

For whoever writes `types` and what goes with it in `runtimes/NAME.c`. The
declarations, with a line on each field, are in `src/heap.h` (`HeapType` to
`HeapTypes`, `ObjectField`, `HeapObject`, and the end of `Runtime`).
How far each language is: [by-type-status.md](by-type-status.md).
Haskell's is in `runtimes/ghc.c`; `tests/by_type_rt.c` is a made-up one that
says what a test wants.

There are nine functions. Only the first is needed.

| function | the question | left out (0) |
|---|---|---|
| `types` | which types are there, how many of each, how many bytes, and which points to which? | no map by type: the grain isn't offered, and the program opens by call site or by address |
| `values` | some objects of one type, with their fields | the type has no tab `values`, only its counts and links |
| `value_at` | one of them once more | nothing stands beside a row, and an object can't be followed |
| `held_by` | what points to this object? | the part `held by` says that nothing was found |
| `value_whole` | a value of which a field shows only the beginning | the beginning is all there is to read |
| `objects_at` | whose are these addresses? | what the search in memory finds is told by its box, not by its object |
| `places` | where in the source are objects of this type made? And with an empty key: of all types | the part `source` doesn't say it; by call site all of the runtime's memory is one box |
| `values_made` | the objects of a type that one of those places made | by call site a line's box has only the tab `made`, no objects |
| `refs` | which words of these chunks are references? | by call site, by address and in `shape` any word that is an address in a chunk counts as a pointer |

## When they are asked

`types` is asked at a new look at the program, and not again before ten times
as long has passed as the last answer took: 20 ms is asked every second,
half a second every five. It is never asked in a pause. The others are asked
when somebody opens a type or stands on a row, and again at each look for as
long as they do.

The program runs while you read it. What you read may be of two moments:
check it (a header's numbers agree, a block is still the block it was), read
again if they don't, and if that doesn't help, answer `false` or 0. The map
then keeps what you said last. **No answer is better than half of one**: a
type that is missing from one answer looks as if it had been freed.

**A big heap in parts.** A look should not stand still for more than about
a third of a second. If you need longer, copy what you need at once, so that
the answer is of one moment, work on it for that long, and answer `false`
with `working`, how many hundredths are done. You are asked again at the next
look and go on. The map says how far you are, or shows your last answer. The
copy lies on the machine of whoever looks, beside the program: take no more
than a quarter of the memory that is available (`Rt_MemoryFree`), and say so
if that isn't enough. Everything that belongs together is read in one go, and
again if a collection ended meanwhile, or had begun and wasn't through: that
their number is the same before and after isn't enough.

If you see that you never will be able to answer for this program (a version
you don't know, a build without what you need), say why in `never` and
answer `false`. The program is then shown by call site, and the reason said
once. Don't guess at a layout you haven't tried.

`chunks` are those your own `walk` gave at the last look; with `also_malloc`
those of malloc, too; without a walk there are none, and `n` is 0. They may
be older than a collection.

The arena is yours until the next answer. Copy into it what you point to
from elsewhere.

## `types`

What must be there: `key`, `name`, `whose`, `count`, `bytes`.

- **`key`** is how a type is known from look to look, and its box by it.
  Never an address or a number given out at the start. Two entries with one
  key are added up. It may hold any letters.
- **`module` and `name`** as they stand in the source. No module: empty.
- **`whose`** decides where it stands. `Whose_Own`: what the program's writer
  wrote; it gets the room. `Whose_Library`: all that came with the language or
  was installed; one closed box. `Whose_Runtime`: what the runtime has for
  itself. Say in `told`, in one sentence, by what you decide.
- **`count`, `bytes`** of what is in use, or outlived a collection, if your
  collector has generations. What was made since goes into `young_count` and
  `young_bytes`: the map says it apart, and never calls it growing.
  Unknown which is which: all in `count`, and `growing` will also show garbage
  that wasn't collected yet.
- **`counted`**: set it if nothing dead is ever among them (Python).
- **What belongs to an object is counted with it**: a list's table with the
  list, not as an array nobody asked for. Unless it is an object of its own
  in the language (Java's `char[]`): then the links say it.

`links`: how many pointers go from objects of one type to objects of
another, by their places in `types`. From them the map estimates what the
program's own types hold. If you can go from object to object, do it
yourself, set `holds_known`, and give `holds` and `held`: each object once,
with the nearest of the program's own. Don't go through classes, modules and
functions, or everything is held by everything.

`rooms`: memory the runtime has and no object is in. Only what is in memory;
what is merely reserved isn't counted by the kernel either. `unread`: bytes
that are in use and that you could not make out. Say them. The map adds all
up to what the kernel says the program has, and shows the rest as "not
known".

`malloc_bytes`, `malloc_count`: of malloc's chunks that you counted among
the types, so that they aren't counted twice.

`made`, `Type_Thunk`, `hint`: for what is put off until somebody needs it.
Other languages leave them alone.

## `values`, `value_at`, `held_by`

- **A field**: `name` as in the source, `says` its value in a few words
  (`42`, `"Ada"`, `true`), or, if it points to an object, `to`, `to_key` and,
  if you have it, `to_mark`. A pointer to something that says itself well (a
  string, a boxed number) has both. `off` and `len` are where in the object it is, from
  `addr`; the part `bytes` is annotated by them.
- **`type` and `within`** may stay empty. `type`: the value's type as the
  language writes it (`String`), where `to_key` is called otherwise (`:`).
  `within`: the types of the records a field was unpacked from, `Line.Point`
  for `first.from.px`.
- **`says` of an object** is what a pointer to it shows: a string its text, a
  list `3 of them`. At most 80 letters. Empty, and the type's name is shown.
- **`addr`** is where the object begins, header and all; `size` from there.
  If its type counts more for it (what lies before it, a table of its own),
  that is `bytes`: all objects' together are the type's.
- **`data`, `data_len`** for what is its bytes: a string, a byte array, a
  buffer. Where they are, without the header, wherever that is. Leave them
  0 for an array of objects.
  They stand under the object's own bytes, called its content. A type whose
  objects are nothing but their bytes has the kind `Type_Bytes`: of it only
  the content is shown.
- **`full`** is how long a value is of which `says` is only the beginning: a
  text's letters, a list's items, a buffer's bytes. If you don't know (a lazy
  list may be endless), leave it 0 and end `says` in `...`.
- **`objects_at`** is asked for many addresses at once, up to 128, of one
  reading: the search in memory has found something there and wants to
  say in which object, and in which field of it. An address may lie
  anywhere in the object, also in what the language keeps before its
  beginning. Leave empty what you can't tell; never guess. Say `Life_Dead`
  only if the collector says so already.
- **`value_whole`** is asked for one value, when somebody stands on it, and
  not for a page. A text comes as it is, with its line ends, at most as many
  letters as asked for, never cut within one; of a list or a map the first
  few hundred items. For bytes that are no text answer nothing.
- **`made`** and **`places`**: the nearest line of the program's own code, not
  the library's that did it for it. `places` without a count says that the
  code there makes such objects, not that it made these. Say in `told` what it
  would take to know more. More information gives more lines, and never
  another grouping: by `module` it is the same with it and without.
- **`place`** and **`to_place`**: the `id` of the place `places` counts the
  object at, made by `Rt_PlaceId` everywhere, 0 if no line is known. A line's
  box and the links into it go by that: an id that differs shows as an empty
  page. If the function or the module can't be told at every look, leave them
  out of the id on all sides.
- **`values_made`** gives a place's objects in the order `values` has them,
  first as many as `places` counts there, then those it leaves out (the young
  ones of a collector). Place 0: all of which no line is known.
- **`mark`** is for collectors that move objects: a hash of the content, by
  value and never by address, by which the object is found again. If yours
  doesn't move, 0 will do, and `value_at` looks whether an object of that type
  still is at `addr`.
- **`when`** is the number of the collection an object was read after. Its
  address is good only as long as that number is the same: after another
  collection something else may be there, of the same type and saying the
  same. `value_at` gets it back. The same number: look at `addr`. Another:
  go by the mark, if exactly one has it, else `false`. A heap in which
  nothing moves says 0, always; there somebody else can still be at an
  address after a free, and only type and mark tell.
- `value_at` answers `false` rather than give another object.
- **What holds an object and is none itself** (a stack, a static field, a
  handle) goes into `held_by` with an empty `key` and `says` saying what it is.
  An object nobody holds is a strong word: a stranger reads a leak.
- Nothing here is written into the program. Set `moves` in your `Runtime` if
  your collector moves objects: then no grain offers to change anything.

## `refs`

By call site, by address and in `shape` a chunk points to another if a word
of it is an address there. For your objects you know better: letters, hashes
and leftovers behind an object's end are no references. You are given the
beginnings of many chunks at once and a bit for each word, all set. Clear
those that are none; leave a chunk alone if you can't tell what it is. It is
asked of every chunk at every look: tell it from the bytes, and keep what
you had to ask the program for. `p` is 0 in a pause: answer by what you know.
A weak reference holds nothing, so it is none.

## Before you hand it over

- A toy whose numbers you know, so many of each class, all in use, checked
  against the runtime's own count if it has one (`jmap -histo`,
  `sys.getallocatedblocks`, `+RTS -hT`).
- A second toy, or a switch, that leaks: `growing` must name the class and
  not the strings it holds.
- 60 looks a second apart at a program that allocates and collects: every
  type is there in every one of them.
- A real program that you didn't write, at rest and at work. At rest nothing
  grows.
- What a look costs with a heap of 100 MB.

## What has cost us time

- `Rt_CacheSlot` puts the key in, also when you only want to know whether it
  is there.
- Behind an object's end, up to the end of its block, there is what was there
  before. Old pointers there look as good as new ones.
- `&array[f(x)]` where `f` may move the array: ask `f` first, then index.
- Types that are there but never named hide best. Look at the names as text:
  one letter that is wrong is memory written over.
