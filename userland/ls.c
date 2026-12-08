// ls.c - list the files in a directory (only "/" exists for now).
#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include <errno.h>

int main(int argc, char** argv) {
    const char* path = (argc > 1) ? argv[1] : "/";
    DIR* d = opendir(path);
    if (!d) {
        printf("ls: %s: %s\n", path, strerror(errno));
        return 1;
    }

    int files = 0, dirs = 0;
    unsigned long bytes = 0;
    struct dirent* e;
    errno = 0;
    while ((e = readdir(d)) != 0) {
        if (e->d_type == DT_DIR) {
            printf("  %-12s       <DIR>\n", e->d_name);
            dirs++;
        } else {
            printf("  %-12s  %10u\n", e->d_name, e->d_size);
            files++;
            bytes += e->d_size;
        }
    }
    int err = errno;
    closedir(d);
    if (err) {
        printf("ls: %s: %s\n", path, strerror(err));
        return 1;
    }
    printf("%d file(s), %lu bytes, %d dir(s)\n", files, bytes, dirs);
    return 0;
}