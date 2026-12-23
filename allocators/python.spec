# CPython's own allocator (pymalloc): objects of 512 bytes or less come
# from its pools; bigger ones from malloc, which it then calls its own.
# Probed where it really is (the functions behind PyObject_Malloc's
# pointer), so calls that were inlined are seen too.
allocator python
title python objects
detect _PyObject_Malloc PyObject_Malloc
runtime function _PyObject_* PyObject_Malloc PyObject_Calloc PyObject_Realloc PyObject_Free PyObject_GC_* _PyObject_GC_* gc_alloc PyMem_* _PyMem_* pymalloc_* PyType_GenericAlloc _PyType_AllocNoTrack

alloc _PyObject_Malloc                            size=arg2 addr=ret
alloc _PyObject_Calloc                            size=arg2*arg3 addr=ret
realloc _PyObject_Realloc                         old=arg2 size=arg3 addr=ret
free _PyObject_Free                               addr=arg2
describe python
