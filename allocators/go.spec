# Go's runtime: it maps its heap itself (not through the C library) and
# frees by collecting, so nothing can be probed safely for each chunk (a
# probe on return breaks when Go moves a goroutine's stack). Its heap is
# walked instead, at each look (runtimes/go.c): every object a chunk. What
# else it maps is named on the map: its goroutine stacks, the collector's.
allocator go
title Go heap
detect runtime.mallocgc
abi go
runtime function runtime.*
describe go
