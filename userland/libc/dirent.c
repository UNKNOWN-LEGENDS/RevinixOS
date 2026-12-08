#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/syscall.h>

DIR* opendir(const char* path) {
    int fd = open(path, O_DIRECTORY);    // ENOTDIR if it's a file
    if (fd < 0) return 0;                // errno set by open()
    DIR* d = malloc(sizeof(DIR));
    if (!d) { close(fd); errno = ENOMEM; return 0; }
    d->fd = fd;
    return d;
}

struct dirent* readdir(DIR* d) {
    long r = __syscall3(SYS_READDIR, d->fd, (long)&d->ent, 0);
    if (r < 0) { errno = (int)-r; return 0; }
    return r ? &d->ent : 0;              // 0 = no more entries
}

int closedir(DIR* d) {
    int r = close(d->fd);
    free(d);
    return r;
}