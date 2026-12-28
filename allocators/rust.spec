# Rust's global allocator: every allocation of a Rust program goes through
# these, whichever allocator it chose (the system's, jemalloc, mimalloc),
# so the call sites are Rust's own. Newer Rust mangles them
# (_RNv..._7___rustc12___rust_alloc): "*" matches any name ending so.
# The alloc crate's own functions (Vec, String, format!, Box) are left out of
# call sites too, by their names as read: the site is who used them.
# With LTO they may be inlined away; the allocator underneath still shows.
allocator rust
title Rust allocations
detect *___rust_alloc __rust_alloc
over another
# the default, Rust's own way to the C library's malloc: a program that chose another allocator doesn't have it
malloc *___rdl_alloc __rdl_alloc
runtime function *___rust_alloc *___rust_dealloc *___rust_realloc *___rust_alloc_zeroed *___rdl_alloc *___rdl_dealloc *___rdl_realloc *___rdl_alloc_zeroed __rust_alloc __rust_dealloc __rust_realloc __rust_alloc_zeroed __rdl_alloc __rdl_dealloc __rdl_realloc __rdl_alloc_zeroed _ZN5alloc* _RN*5alloc* alloc::*

# __rust_alloc(size, align), __rust_dealloc(ptr, size, align), __rust_realloc(ptr, old_size, align, new_size)
alloc *___rust_alloc __rust_alloc                  size=arg1 addr=ret
alloc *___rust_alloc_zeroed __rust_alloc_zeroed    size=arg1 addr=ret
realloc *___rust_realloc __rust_realloc            old=arg1 size=arg4 addr=ret
free *___rust_dealloc __rust_dealloc               addr=arg1
