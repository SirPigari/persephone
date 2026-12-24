#include <stdio.h>
#include "watcher_bytes/platform.h"
#define PERSEPHONE_IMPLEMENTATION
#include "persephone.h"

typedef struct {
    int value;
    char name[256];
    double pi;
} State;

const State DEFAULT_STATE = {
    .name = "example",
    .value = 0,
    .pi = 3.14159
};

int main(void) {
    State state = DEFAULT_STATE; /* could be anything, gets overwritten by persephone_get() */
    /* Initialize the persephone state with the default state, technically not necessary but better to do*/
    PersephoneStatus status = persephone_init(&DEFAULT_STATE, sizeof DEFAULT_STATE);
    /* PSTATUS_IS_ERR is a shorthand for checking if the status indicates an error */
    if (PSTATUS_IS_ERR(status)) {
        fprintf(stderr, "could not initialize state: %s\n", persephone_strstatus(status));
        return 1;
    }

    const void* saved; size_t saved_n;
    status = persephone_get(&saved, &saved_n);
    if (PSTATUS_IS_ERR(status)) {
        fprintf(stderr, "could not read state\n");
        return 1;
    }
    if (saved_n != sizeof(State)) {
        fprintf(stderr, "unexpected state size\n");
        return 1;
    }
    state = *(const State*)saved;

    /* Shows the value is changing */
    printf("Current value: %d\n", state.value++);
    
    if (PSTATUS_IS_ERR(persephone_save(&state, sizeof state))) {
        fprintf(stderr, "could not save state\n");
        return 1;
    }
    return 0;
}
