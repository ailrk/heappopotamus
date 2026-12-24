# PHP's Zend memory manager: its own heap of chunks (2 MB) and pages, given
# out by emalloc in size bins, each bin a function of its own.
allocator php
title PHP (Zend) heap
describe php
detect _emalloc zend_mm_alloc_heap
runtime function _emalloc* _efree* _ecalloc _erealloc* _safe_emalloc _safe_erealloc _estrdup _estrndup zend_mm_*

alloc _emalloc _emalloc_large _emalloc_huge _safe_emalloc  size=arg1 addr=ret
alloc _ecalloc                                    size=arg1*arg2 addr=ret
alloc _emalloc_8   size=8 addr=ret
alloc _emalloc_16  size=16 addr=ret
alloc _emalloc_24  size=24 addr=ret
alloc _emalloc_32  size=32 addr=ret
alloc _emalloc_40  size=40 addr=ret
alloc _emalloc_48  size=48 addr=ret
alloc _emalloc_56  size=56 addr=ret
alloc _emalloc_64  size=64 addr=ret
alloc _emalloc_80  size=80 addr=ret
alloc _emalloc_96  size=96 addr=ret
alloc _emalloc_112 size=112 addr=ret
alloc _emalloc_128 size=128 addr=ret
alloc _emalloc_160 size=160 addr=ret
alloc _emalloc_192 size=192 addr=ret
alloc _emalloc_224 size=224 addr=ret
alloc _emalloc_256 size=256 addr=ret
alloc _emalloc_320 size=320 addr=ret
alloc _emalloc_384 size=384 addr=ret
alloc _emalloc_448 size=448 addr=ret
alloc _emalloc_512 size=512 addr=ret
alloc _emalloc_640 size=640 addr=ret
alloc _emalloc_768 size=768 addr=ret
alloc _emalloc_896 size=896 addr=ret
alloc _emalloc_1024 size=1024 addr=ret
alloc _emalloc_1280 size=1280 addr=ret
alloc _emalloc_1536 size=1536 addr=ret
alloc _emalloc_1792 size=1792 addr=ret
alloc _emalloc_2048 size=2048 addr=ret
alloc _emalloc_2560 size=2560 addr=ret
alloc _emalloc_3072 size=3072 addr=ret
realloc _erealloc _erealloc2 _safe_erealloc       old=arg1 size=arg2 addr=ret
free _efree _efree_large _efree_huge _efree_8 _efree_16 _efree_24 _efree_32 _efree_40 _efree_48 _efree_56 _efree_64 _efree_80 _efree_96 _efree_112 _efree_128 _efree_160 _efree_192 _efree_224 _efree_256 _efree_320 _efree_384 _efree_448 _efree_512 _efree_640 _efree_768 _efree_896 _efree_1024 _efree_1280 _efree_1536 _efree_1792 _efree_2048 _efree_2560 _efree_3072  addr=arg1
