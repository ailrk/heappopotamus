# V8, the JavaScript engine of Node.js (and of anything embedding it with
# its postmortem constants, v8dbg_*): its heap is pages it maps itself,
# objects one after another, each with its map. Walked each look; what each
# object is (its constructor's name, a string's text, a property's name and
# value) from V8's own description of itself.
allocator node
title V8 heap
detect _ZN2v87Isolate3NewERKNS0_12CreateParamsE
describe node
