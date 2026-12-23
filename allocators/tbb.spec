# Intel oneTBB's scalable allocator (libtbbmalloc), and its proxy that takes
# over malloc's names.
allocator tbb
title TBB scalable allocator
detect scalable_malloc
runtime module libtbbmalloc*
runtime function scalable_* rml::*

alloc scalable_malloc                             size=arg1 addr=ret
alloc scalable_calloc                             size=arg1*arg2 addr=ret
alloc scalable_aligned_malloc                     size=arg1 addr=ret
alloc scalable_posix_memalign                     size=arg3 addr=[arg1+0]
realloc scalable_realloc                          old=arg1 size=arg2 addr=ret
realloc scalable_aligned_realloc                  old=arg1 size=arg2 addr=ret
free scalable_free scalable_aligned_free          addr=arg1
