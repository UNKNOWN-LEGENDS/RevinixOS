// kid.c - a small child for spawntest: sleeps a little, then exits with its
// own pid as the exit code, so the parent can check it got the right status.
#include <stdio.h>
#include <unistd.h>

int main(void) {
    int pid = getpid();
    msleep(100 * (pid % 3));            // siblings finish in a different order
    printf("[kid %d] done, exiting with code %d\n", pid, pid);
    return pid;
}