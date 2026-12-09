/* Bounded integration-test workload: at most 48 MiB, at most 8 seconds. */
#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
int main(void)
{
    void *blocks[48]; struct timespec delay = {0, 50000000};
    for (int i = 0; i < 48; i++) {
        blocks[i] = malloc(1024 * 1024);
        if (!blocks[i]) return 2;
        memset(blocks[i], i + 1, 1024 * 1024);
        nanosleep(&delay, NULL);
    }
    sleep(5);
    for (int i = 0; i < 48; i++) free(blocks[i]);
    return 0;
}
