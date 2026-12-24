#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include "../watcher_bytes/platform.h"
#define PERSEPHONE_IMPLEMENTATION
#include "../persephone.h"

static int state = 0;

int main(int argc, char** argv) {
    int crash = argc == 2 && strcmp(argv[1], "crash") == 0;

    persephone_init(&state, sizeof state);

    const void* saved;
    size_t saved_n;
    persephone_get(&saved, &saved_n);
    int prev = *(const int*)saved;
    printf("run: %d%s\n", prev, crash ? " (crashing)" : "");

    persephone_watcher_set(WATCHER_FLAG_IGNORE_SEGFAULTS, 0);

    int next = prev + 1;
    persephone_save(&next, sizeof next);

    if (crash) {
        raise(SIGSEGV);
    }
    return 0;
}
