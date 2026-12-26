#include "np_matching2.h"

#include <stdio.h>
#include <string.h>

/*
 * SPRX entry point. Called when the module is loaded into a game process
 * via sceKernelLoadStartModule (triggered by ChronicInjector/ploader).
 */

/* PS5 module entry points */
int module_start(size_t args, const void *argp)
{
    (void)args;
    (void)argp;

    fprintf(stderr, "[jbn-hook] module_start: initializing hooks\n");

    if (jbn_np_matching2_init() != 0) {
        fprintf(stderr, "[jbn-hook] Failed to initialize NpMatching2 hooks\n");
        return -1;
    }

    fprintf(stderr, "[jbn-hook] NpMatching2 hooks installed\n");

    /* TODO: Read title ID from process info and load game-specific module */

    return 0;
}

int module_stop(size_t args, const void *argp)
{
    (void)args;
    (void)argp;

    fprintf(stderr, "[jbn-hook] module_stop: cleaning up\n");
    jbn_np_matching2_cleanup();

    return 0;
}
