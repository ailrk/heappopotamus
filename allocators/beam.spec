# Erlang's runtime (the BEAM, Elixir's too): every process has a heap of
# its own (a young one, and an old one once it has collected), found each
# look from the process table; what is on them (tuples, lists, binaries,
# maps, by atom) is read from them.
allocator beam
title Erlang processes
detect erts_garbage_collect
runtime function erts_alcu_* erts_sys_alloc erts_sys_realloc erts_sys_free erts_alloc_*
describe beam
