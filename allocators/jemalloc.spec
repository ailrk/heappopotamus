# jemalloc: FreeBSD's, Redis's, many a Rust program's. Stock it takes over
# malloc's names; built with a prefix it keeps its own (je_, _rjem_ for Rust).
allocator jemalloc
detect mallocx je_mallocx _rjem_mallocx
runtime module libjemalloc.so*
runtime function je_* _rjem_* jemalloc_* imalloc* ialloc* ifree* arena_* tcache_*

alloc malloc je_malloc _rjem_malloc               size=arg1 addr=ret
alloc mallocx je_mallocx _rjem_mallocx            size=arg1 addr=ret
alloc calloc je_calloc _rjem_calloc               size=arg1*arg2 addr=ret
alloc aligned_alloc je_aligned_alloc _rjem_aligned_alloc  size=arg2 addr=ret
alloc memalign je_memalign _rjem_memalign         size=arg2 addr=ret
alloc valloc je_valloc _rjem_valloc               size=arg1 addr=ret
alloc pvalloc je_pvalloc _rjem_pvalloc            size=arg1 addr=ret
alloc posix_memalign je_posix_memalign _rjem_posix_memalign  size=arg3 addr=[arg1+0]
realloc realloc je_realloc _rjem_realloc          old=arg1 size=arg2 addr=ret
realloc rallocx je_rallocx _rjem_rallocx          old=arg1 size=arg2 addr=ret
free free je_free _rjem_free                      addr=arg1
free dallocx je_dallocx _rjem_dallocx             addr=arg1
free sdallocx je_sdallocx _rjem_sdallocx          addr=arg1
free free_sized je_free_sized _rjem_free_sized    addr=arg1
free free_aligned_sized je_free_aligned_sized _rjem_free_aligned_sized  addr=arg1
