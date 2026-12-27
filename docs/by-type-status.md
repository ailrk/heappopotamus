# By type: how far each language is

Which language's map by type can be relied on, and for what. A line is
changed by whoever knows it, with the day. "Tested" means by somebody who
didn't write it. Last change: 2026-12-27.

| language | which types, how many | their values | tested | tried on a real program | versions | what it can't, or still lacks |
|---|---|---|---|---|---|---|
| Haskell | exact, also with `-N`, `--nonmoving-gc` and one generation | yes; always the right object | types and names of fields yes; values: always the right object; what was mended in the numbers since not yet by somebody else | noodleOS, a web server | GHC 9.10, 9.12 | fields have names only from GHC 9.8 on (or with `DuplicateRecordFields`) and with symbols; without a name a Word, a Char or a number smaller than a word is told as an Int, and the page says so |
| Python | exact | yes, by name | types and values yes | a pandas script, yt-dlp | 3.12, 3.13, 3.14, also with the debug allocator | 3.11, 3.15 and builds without the GIL open by call site; two objects of one class at one address, one after the other, can't be told apart |
| Go | 94 to 97 % of what is in use in a web service, 98 to 99 % in Go's compiler at work | yes, by name, and what holds them, goroutines' stacks too | types and values yes | Go's own compiler, a made-up web service | 1.26, 1.27 | small things that only a stack leads to have no type; before 1.22, and programs without symbols, it opens by call site |
| Java | exact with G1, Serial and Parallel, as `jcmd PID GC.class_histogram -all` has it; what is in use traced from threads and classes, within 0.5 % | yes, by name; lists and maps by their items; found again after a collection, or said to be gone | types and values yes (lopan-hub-qa) | Jenkins, 2 million objects | HotSpot 17, 21, 25 | ZGC opens by call site; with Shenandoah `growing` can be wrong for a look; over 512 MB no links and no values; what only native code holds counts as just made; Spring's nested jars, arm64 and other vendors' JVMs not tried |
| .NET | exact: as `dotnet-dump` counts them, with the workstation's collector and the server's, regions and segments | yes, by name, texts whole | yes, types and values, in .NET 8 and 10 | Jellyfin | 8, 9, 10 | other versions open by call site; a generic struct in an object is opened only if one like it was seen by itself (`Nullable` always); programs in a single file have no names; threads' stacks and handles are not looked at for what holds an object; which line makes them isn't said; at a thousand collections a second only every second look has an answer |
| Erlang, Elixir, Gleam (BEAM) | exact, with every kind of ETS table | yes, but for pairs, of which only the number is told | types yes, and values, on programs of the testers' own | Livebook | OTP 27, 28 | other versions open by call site and say so; of a process that never rests only its size; a Gleam program, `+JPperf`, the emulator without its JIT and arm64 weren't tried; where a term was made isn't known, nor a long value whole |
| C | being built | the table by call site, which can be changed as well | | | | |

Before a line may say "stable": tested by somebody else, types and values;
a real program at rest, where nothing grows, and at work, where no type
vanishes; the versions that were really tried named, and what isn't tried
opening by call site with the reason (`never`).
