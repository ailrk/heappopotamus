/*
 * The runtimes heappopotamus knows from the inside, one file each in this
 * directory, each a Runtime (heap.h) with the hooks it has: a spec's
 * `describe` names one (allocators/NAME.spec). A new runtime: a file here
 * defining its Runtime, listed below, and in the justfile's `runtimes`.
 */
#include "heap_rt.h"

extern Runtime const Runtime_Ghc, Runtime_Python, Runtime_Go, Runtime_OCaml, Runtime_Jvm, Runtime_Dotnet;

Runtime const *const g_runtimes[] = { &Runtime_Ghc,   &Runtime_Python, &Runtime_Go,
                                      &Runtime_OCaml, &Runtime_Jvm,    &Runtime_Dotnet };
u32 const g_runtime_count = ArrayCount(g_runtimes);
