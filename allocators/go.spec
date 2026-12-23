# Go's runtime: it maps its heap itself (not through the C library) and
# frees by collecting, so nothing can be probed safely for each chunk (a
# probe on return breaks when Go moves a goroutine's stack). What it maps
# is named on the map: its heap arenas, its goroutine stacks.
allocator go
title Go heap
detect runtime.mallocgc
abi go
runtime function runtime.*
describe go
