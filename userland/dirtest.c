// dirtest.c - listing a directory: opendir / readdir / closedir (SYS_READDIR).
// Exit code = number of failed checks.
#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/syscall.h>

static int failures = 0;

static void check(int ok, const char* what) {
    printf("[dirtest] %-42s %s\n", what, ok ? "ok" : "FAILED");
    if (!ok) failures++;
}

int main(void) {
    // 1. list the root directory
    DIR* d = opendir("/");
    check(d != 0, "opendir(\"/\")");
    int count = 0, saw_readme = 0, saw_kid = 0, types_ok = 1;
    unsigned readme_size = 0;
    struct dirent* e;
    errno = 0;
    while ((e = readdir(d)) != 0) {
        count++;
        if (e->d_type != DT_REG) types_ok = 0;
        if (strcmp(e->d_name, "README.TXT") == 0) { saw_readme = 1; readme_size = e->d_size; }
        if (strcmp(e->d_name, "KID.ELF") == 0) saw_kid = 1;
    }
    check(errno == 0, "readdir() ends with NULL, errno 0");
    check(readdir(d) == 0 && errno == 0, "...and stays at the end");
    closedir(d);
    printf("[dirtest] %d entries, README.TXT is %u bytes\n", count, readme_size);
    check(count >= 20, "all the files are there (20+)");
    check(saw_readme && saw_kid, "README.TXT and KID.ELF are listed");
    check(types_ok, "every entry is a regular file");

    // 2. the size it reports is the real size
    int fd = open("README.TXT", O_RDONLY);
    char buf[256];
    long total = 0, n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) total += n;
    close(fd);
    check(total == (long)readme_size, "README.TXT: listed size = bytes read()");

    // 3. listing again gives the same entries
    d = opendir(".");
    int again = 0;
    while (readdir(d)) again++;
    closedir(d);
    check(again == count, "opendir(\".\") lists the same entries");

    // 4. errors
    check(opendir("README.TXT") == 0 && errno == ENOTDIR, "opendir() a file (ENOTDIR)");
    check(opendir("NOPE") == 0 && errno == ENOENT, "opendir() a missing name (ENOENT)");
    fd = open("/", O_RDONLY);
    check(read(fd, buf, 10) == -1 && errno == EISDIR, "read() a directory (EISDIR)");
    check(__syscall3(SYS_READDIR, fd, 0x10, 0) == -EFAULT, "readdir into a bad pointer (EFAULT)");
    check(__syscall3(SYS_READDIR, fd, (long)0xFFFF800000000000, 0) == -EFAULT,
          "readdir into the kernel (EFAULT)");
    close(fd);
    struct dirent ent;
    check(__syscall3(SYS_READDIR, 0, (long)&ent, 0) == -ENOTDIR, "readdir on the console (ENOTDIR)");
    check(__syscall3(SYS_READDIR, 99, (long)&ent, 0) == -EBADF, "readdir on a bad fd (EBADF)");

    printf("[dirtest] %d check(s) failed\n", failures);
    return failures;
}