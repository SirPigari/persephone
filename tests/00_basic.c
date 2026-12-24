#include <stdio.h>
#include "../watcher_bytes/platform.h"
#define PERSEPHONE_IMPLEMENTATION
#include "../persephone.h"

static int state = 0;

int main(void) {
    PersephoneStatus st = persephone_init(&state, sizeof state);
    if (PSTATUS_IS_ERR(st)) {
        fprintf(stderr, "init: %s\n", persephone_strstatus(st));
        return 1;
    }

    const void* saved;
    size_t saved_n;
    st = persephone_get(&saved, &saved_n);
    if (PSTATUS_IS_ERR(st)) {
        fprintf(stderr, "get: %s\n", persephone_strstatus(st));
        return 1;
    }
    int prev = *(const int*)saved;
    printf("run: %d\n", prev);

    int next = prev + 1;
    st = persephone_save(&next, sizeof next);
    if (PSTATUS_IS_ERR(st)) {
        fprintf(stderr, "save: %s\n", persephone_strstatus(st));
        return 1;
    }
    return 0;
}
