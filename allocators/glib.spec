# GLib (GTK and GNOME programs): g_malloc and its kin are malloc underneath,
# so they are seen anyway; marking them the runtime's makes the call sites
# the program's own, not g_malloc. g_slice gives out blocks of its own.
allocator glib
title GLib slices
detect g_malloc g_slice_alloc
runtime function g_malloc g_malloc0 g_malloc_n g_malloc0_n g_realloc g_realloc_n g_try_malloc g_try_malloc0 g_try_realloc g_strdup g_strndup g_strdup_printf g_strdup_vprintf g_memdup g_memdup2 g_new* g_slice_*

alloc g_slice_alloc g_slice_alloc0                size=arg1 addr=ret
alloc g_slice_copy                                size=arg1 addr=ret
free g_slice_free1                                addr=arg2
