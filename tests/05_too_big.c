#include <stdio.h>
#include <stdlib.h>
#include "../watcher_bytes/platform.h"
#define PERSEPHONE_IMPLEMENTATION
#include "../persephone.h"

static int state = 0;

int main(void) {
    persephone_init(&state, sizeof state);

    size_t n = PERSEPHONE_STATE_SIZE + 1;
    char* big = malloc(n);
    if (!big) return 1;

    PersephoneStatus st = persephone_save(big, n);
    printf("oversize save: %s\n", persephone_strstatus(st));
    free(big);
    return st == PSTATUS_STATE_TOO_BIG ? 0 : 1;
}
