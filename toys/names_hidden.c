/* the third file of toys/names.c: it knows what an owner has */
#include "names.h"

#include <stdlib.h>

struct hidden {
    int secret;
    int more;
};
void hidden_make(void) {
    for (int i = 0; i < 8; i++) {
        struct hidden *is = malloc(sizeof *is);
        *is = (struct hidden){ 500 + i, 3 };
        owners[i] = malloc(sizeof *owners[i]);
        *owners[i] = (struct owner){ is, i };
    }
}
