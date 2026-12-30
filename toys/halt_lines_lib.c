/* a library that toys/halt_lines.cc loads later */
#include <stdlib.h>

static void *volatile sink;

void later(void) {
    sink = malloc(301); /* at: later */
    free(sink);
}
