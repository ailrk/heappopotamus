# The threads' stacks: no allocator's, but read as one. Every program has
# them (`detect *`: any function), so every map has each thread's stack as
# a region of its own, its frames as chunks, each named by its function.
allocator stack
title Stacks
detect *
describe stack
