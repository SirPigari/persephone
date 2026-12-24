#include <stdio.h>
#include <stdlib.h>
#include "../watcher_bytes/platform.h"
#define PERSEPHONE_IMPLEMENTATION
#include "../persephone.h"

static int state = 0;

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    int code = atoi(argv[1]);

    persephone_init(&state, sizeof state);

    const void* saved;
    size_t saved_n;
    persephone_get(&saved, &saved_n);
    int prev = *(const int*)saved;
    printf("run: %d, exiting with %d\n", prev, code);

    PersephoneStatus st = persephone_watcher_set(WATCHER_FLAG_WRITE_ONLY_ON_ONE_EXIT_CODE, 3);
    if (st != PSTATUS_WATCHER_UPDATED) {
        fprintf(stderr, "flag: %s\n", persephone_strstatus(st));
        return 1;
    }

    int next = prev + 1;
    persephone_save(&next, sizeof next);
    return code;
}
