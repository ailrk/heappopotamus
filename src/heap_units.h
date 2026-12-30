/*
 * heap_units.h: what a number is of, said by its type. C lets one be put for the other all the same; who reads it sees which it is.
 */
#pragma once

#include "base_types.h"

typedef u64 Addr;      /* a place in the program's memory as it runs */
typedef u64 Ms;        /* a time or a span, in milliseconds */
typedef u64 BootTicks; /* a time, in the kernel's ticks since the machine began: when a process did (/proc/PID/stat) */
