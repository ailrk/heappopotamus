#ifndef HEAP_GDB_H
#define HEAP_GDB_H

/*
 * From the map into gdb: `heappopotamus gdb PID [ADDRESS]`, a command of its own in the user's terminal, beside the one that
 * serves the map. The two speak through the program's ring (tap.h: wants_in), which any process of the user's can open. While gdb has
 * the program the map goes on: what it allocates and frees is still told.
 */

#include "heap.h"

/* the command: it lets gdb in, is there for as long as gdb runs, and lets the program go on then. address: the block that is to be
 * $block; empty: the one that it was halted at, if it was. The program's exit code */
int Gdb_Run(String8 pid, String8 address);

/* ---- for who serves the map ---- */

/* what to type for it. addr 0: no block. Empty: the program has no tap that could let gdb in */
String8 Gdb_Command(Arena *arena, Proc *p, u64 addr);
/* a block that is shown, and its type, for when the command comes */
void Gdb_Speaks(Proc *p, u64 addr, String8 type);
/* Who has it; 0: nobody. If the command was killed or came to nothing, and no gdb of its is left, the program goes on by this: to be
 * asked now and then */
i32 Gdb_Inside(Proc *p);
/* that a program which is held is given to who wants in (Halt_GiveTo). tid: the thread that stands in the tap; 0: none does */
HaltNext Gdb_Next(Proc *p, i32 tid);

#endif /* HEAP_GDB_H */
