/* torn: a program whose heap can't be walked half of the time, as if each time a thread stood in the middle of malloc: 6 ms one
 * header in it is wrong, 6 ms all are right. 500 blocks of 1,000 bytes live. (What is attached to looks again a moment later) */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

enum {
    BLOCKS = 500
};

int main(void) {
    static uint64_t *blocks[BLOCKS];
    for (int i = 0; i < BLOCKS; i++)
        blocks[i] = malloc(1000);
    puts("ready");
    fflush(stdout);
    volatile uint64_t *size = &blocks[BLOCKS / 2][-1];
    uint64_t right = *size;
    for (int k = 0; k < 10000; k++) {
        *size = k % 2 ? right : 8;
        nanosleep(&(struct timespec){ 0, 6000000 }, 0);
    }
    return 0;
}
