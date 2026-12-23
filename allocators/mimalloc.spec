# mimalloc: Microsoft's. It may take over malloc's names as well (as
# libmimalloc.so does, or MIMALLOC_OVERRIDE).
allocator mimalloc
detect mi_malloc
runtime module libmimalloc.so*
runtime function mi_* _mi_*

alloc mi_malloc mi_malloc_small mi_new malloc     size=arg1 addr=ret
alloc mi_zalloc mi_zalloc_small                   size=arg1 addr=ret
alloc mi_calloc calloc                            size=arg1*arg2 addr=ret
alloc mi_mallocn mi_new_n                         size=arg1*arg2 addr=ret
alloc mi_malloc_aligned mi_zalloc_aligned mi_new_aligned  size=arg1 addr=ret
alloc mi_aligned_alloc mi_memalign                size=arg2 addr=ret
alloc mi_posix_memalign                           size=arg3 addr=[arg1+0]
alloc mi_heap_malloc mi_heap_zalloc               size=arg2 addr=ret
alloc mi_heap_calloc mi_heap_mallocn              size=arg2*arg3 addr=ret
realloc mi_realloc mi_reallocf mi_rezalloc realloc  old=arg1 size=arg2 addr=ret
realloc mi_heap_realloc                           old=arg2 size=arg3 addr=ret
free mi_free mi_cfree mi_free_size mi_free_aligned mi_free_size_aligned free  addr=arg1
