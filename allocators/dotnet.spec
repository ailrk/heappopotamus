# .NET (CoreCLR): its GC heap is collected, objects moved by the collector,
# so nothing is probed for each; the runtime's own C allocations go through
# glibc's malloc and are seen as any program's. Its GC heap is named on the
# map, and its pages say what each object and field is: the runtime's own
# structures, the names from the assemblies' metadata.
allocator dotnet
title .NET
detect coreclr_initialize
describe dotnet
