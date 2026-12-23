# GHC's runtime: its heap is blocks of 4 KB in megablocks of 1 MB, given
# out in groups by its block allocator. A chunk here is a block group; what
# is in it (closures, by constructor) is read from its memory.
allocator ghc
title GHC heap
detect allocGroupOnNode
runtime function allocGroup* allocLargeChunk* allocMBlockAlignedGroup* allocBlock* allocAlignedGroup*

# bdescr: start at 0, blocks (u32) at 48; a block is 4 KB
alloc allocGroupOnNode allocLargeChunkOnNode allocMBlockAlignedGroupOnNode  size=[ret+48]:4<<12 addr=[ret+0]
free freeGroup                                    addr=[arg1+0]
describe ghc
