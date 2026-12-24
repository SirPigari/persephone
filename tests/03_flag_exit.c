#include <stdio.h>
#include "../watcher_bytes/platform.h"
#define PERSEPHONE_IMPLEMENTATION
#include "../persephone.h"

static int state = 0;

int main(void) {
    persephone_init(&state, sizeof state);

    const void* saved;
    size_t saved_n;
    persephone_get(&saved, &saved_n);
    int prev = *(const int*)saved;
    printf("run: %d\n", prev);

    int next = prev + 100;
    persephone_save(&next, sizeof next);

    PersephoneStatus st = persephone_watcher_set(WATCHER_FLAG_EXIT, 0);
    printf("exit flag: %s\n", persephone_strstatus(st));
    return 0;
}
