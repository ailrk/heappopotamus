# tcmalloc: gperftools' (tc_malloc, and malloc's names too) and Google's own
# (abseil; TCMallocInternal*). A function with two names at one address is
# probed once.
allocator tcmalloc
detect tc_malloc TCMallocInternalMalloc
runtime module libtcmalloc*
runtime function tc_* TCMallocInternal* tcmalloc::*

alloc tc_malloc malloc TCMallocInternalMalloc tc_new TCMallocInternalNew   size=arg1 addr=ret
alloc tc_calloc calloc TCMallocInternalCalloc                     size=arg1*arg2 addr=ret
alloc tc_memalign memalign aligned_alloc TCMallocInternalMemalign TCMallocInternalAlignedAlloc  size=arg2 addr=ret
alloc tc_valloc valloc tc_pvalloc pvalloc                         size=arg1 addr=ret
alloc tc_posix_memalign posix_memalign TCMallocInternalPosixMemalign  size=arg3 addr=[arg1+0]
realloc tc_realloc realloc TCMallocInternalRealloc                old=arg1 size=arg2 addr=ret
free tc_free free tc_cfree tc_delete tc_free_sized TCMallocInternalFree TCMallocInternalDelete TCMallocInternalFreeSized  addr=arg1
