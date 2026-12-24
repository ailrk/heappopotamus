# The JVM (HotSpot): its Java heap is collected, objects moved by the
# collector, so nothing is probed for each; its own C allocations go through
# glibc's malloc and are seen as any program's. What is named comes from the
# JVM itself, by the helper (helpers/jvm, with the JVM's own jcmd): the Java
# heap and the code heaps as regions, the heap's use, and the classes that
# take the most of it, in lopan's stats panel.
allocator jvm
title JVM
detect JNI_CreateJavaVM
helper jvm
describe jvm
