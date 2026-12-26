#include "jbn_gui/gui.h"
#include "daemon.h"

#include <pthread.h>
#include <unistd.h>

static void *daemon_thread(void *arg)
{
    (void)arg;
    char *argv[] = {"jbn-daemon", NULL};
    jbn_daemon_main(1, argv);
    return NULL;
}

int main(int argc, char *argv[])
{
    pthread_t tid;
    pthread_create(&tid, NULL, daemon_thread, NULL);
    pthread_detach(tid);

    sleep(1);

    return gui_main(argc, argv);
}
