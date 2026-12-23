# musl's malloc (mallocng): Alpine's, and static programs', which the tap
# can't load into. Probed in whatever file has it: the program itself when
# it is static, else musl's libc.
allocator musl
title musl malloc
detect __malloc_alloc_meta __libc_malloc_impl __dls3
runtime function __libc_malloc_impl __malloc_* alloc_slot alloc_group __libc_free

alloc malloc __libc_malloc_impl                   size=arg1 addr=ret
alloc calloc                                      size=arg1*arg2 addr=ret
alloc aligned_alloc memalign                      size=arg2 addr=ret
alloc posix_memalign                              size=arg3 addr=[arg1+0]
realloc realloc                                   old=arg1 size=arg2 addr=ret
free free __libc_free                             addr=arg1
