# OCaml 5's runtime: its major heap is pools of 4096 words, each of blocks
# of one size class, and big blocks from malloc; blocks are born in each
# domain's minor heap. A chunk here is a pool; what is in it (blocks, by
# tag: strings, closures by their code, custom blocks by their ops) is read
# from its memory. OCaml keeps no types at run time, so a record or a
# variant is its tag and its fields.
allocator ocaml
title OCaml major heap (pools)
detect caml_init_domains caml_domain_spawn
runtime function caml_*
describe ocaml
