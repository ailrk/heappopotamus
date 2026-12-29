# Not an allocator: the functions many programs wrap malloc in, whose frames
# are left out of call sites so the site is who called them (no probes, and
# never "found": a spec's runtime functions count for every program).
allocator wrappers
title wrappers
# C++'s operator new and delete, where a program has them itself (static libstdc++)
runtime module libstdc++*
runtime function _Znwm _Znam _ZnwmRKSt9nothrow_t _ZnamRKSt9nothrow_t _ZnwmSt11align_val_t _ZnamSt11align_val_t _ZdlPv _ZdaPv _ZdlPvm _ZdaPvm
# the C++ library's containers and strings, by their names as read: the site is who used them
runtime function std::__new_allocator* std::allocator* std::vector* std::__cxx11::basic_string* std::basic_string* std::_Hashtable* std::_Rb_tree* std::deque* std::__detail::* std::_Vector_base* std::__shared_count* std::make_shared* std::__allocated_ptr*
# a class's own operator new and delete (HotSpot's AnyObj, MetaspaceObj...): nw, na, dl, da in its name
runtime function _ZN*nwE* _ZN*naE* _ZN*dlEPv* _ZN*daEPv*
# GNU's x-functions, OpenSSL's
runtime function xmalloc xcalloc xrealloc xzalloc xstrdup xmemdup CRYPTO_malloc CRYPTO_zalloc CRYPTO_realloc CRYPTO_clear_realloc CRYPTO_strdup CRYPTO_strndup CRYPTO_memdup CRYPTO_secure_malloc CRYPTO_secure_zalloc
# HotSpot's: os::malloc and the classes that allocate through it
runtime function _ZN2os6malloc* _ZN2os7realloc* _ZN2os4free* _Z12AllocateHeap* _Z14ReallocateHeap* _ZN8CHeapObj* _ZN11ArenaObj* _ZN5Arena* _ZN5Chunk* _ZN9ChunkPool* _ZN20NMTPreInitAllocation* _ZN2os6strdup* _ZN2os7strndup*
# run-once trampolines: who called them is where the allocation is for
runtime function pthread_once* __pthread_once* __libc_pthread_once* call_once* _ZSt9call_once*
# SQLite's, libuv's, curl's, zlib's
runtime function sqlite3Malloc sqlite3MallocZero sqlite3DbMallocRaw* sqlite3DbMallocZero sqlite3_malloc sqlite3_malloc64 sqlite3Realloc uv__malloc uv__calloc uv__realloc Curl_cmalloc Curl_ccalloc Curl_crealloc zcalloc
