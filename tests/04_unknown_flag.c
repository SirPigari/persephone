#include <stdio.h>
#include "../watcher_bytes/platform.h"
#define PERSEPHONE_IMPLEMENTATION
#include "../persephone.h"

static int state = 0;

int main(void) {
    persephone_init(&state, sizeof state);
    int v = 1;
    persephone_save(&v, sizeof v);

    PersephoneStatus st = persephone_watcher_set((PersephoneWatcherFlag)99, 0);
    printf("unknown flag: %s\n", persephone_strstatus(st));
    return st == PSTATUS_UNKNOWN_FLAG ? 0 : 1;
}
