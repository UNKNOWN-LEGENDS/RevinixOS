// rmtest.c - deleting files (unlink) and the shared open-file table:
// every open of a file sees the same size and clusters, and a file deleted
// while open lives on until its last close (as on Unix).
// Cleans up after itself, so it can run again and again.
// Exit code = number of failed checks.
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>

static int failures = 0;

static void check(int ok, const char* what) {
    printf("[rmtest] %-48s %s\n", what, ok ? "ok" : "FAILED");
    if (!ok) failures++;
}

#define BIG 3000
static unsigned char big[BIG], back[BIG + 100];

static int listed(const char* name) {
    DIR* d = opendir("/");
    struct dirent* e;
    int found = 0;
    while ((e = readdir(d)) != 0)
        if (strcmp(e->d_name, name) == 0) found = 1;
    closedir(d);
    return found;
}

static int make(const char* name, const void* data, int n) {
    int fd = open(name, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) return -1;
    int w = write(fd, data, n);
    close(fd);
    return w == n ? 0 : -1;
}

static long read_all(int fd, unsigned char* buf, long max) {
    long total = 0, n;
    while (total < max && (n = read(fd, buf + total, max - total)) > 0) total += n;
    return total;
}

int main(void) {
    for (int i = 0; i < BIG; i++) big[i] = (unsigned char)(i * 5 + 9);

    // 1. delete a closed file
    check(make("T1.TMP", "hello", 5) == 0 && listed("T1.TMP"), "create T1.TMP");
    check(unlink("T1.TMP") == 0, "unlink(T1.TMP)");
    check(!listed("T1.TMP"), "...not listed any more");
    check(open("T1.TMP", O_RDONLY) == -1 && errno == ENOENT, "...open fails (ENOENT)");
    check(unlink("T1.TMP") == -1 && errno == ENOENT, "...unlink again (ENOENT)");

    // 2. delete a file that is still open: it keeps working until close
    check(make("T2.TMP", big, BIG) == 0, "create T2.TMP (3000 bytes)");
    int fd = open("T2.TMP", O_RDONLY);
    check(fd >= 0 && unlink("T2.TMP") == 0, "open it, then unlink it");
    check(!listed("T2.TMP") && open("T2.TMP", O_RDONLY) == -1, "...the name is gone");
    check(make("T3.TMP", "other file", 10) == 0, "create T3.TMP (may reuse T2's slot)");
    check(read_all(fd, back, sizeof(back)) == BIG && memcmp(back, big, BIG) == 0,
          "...the open fd still reads all 3000 bytes");
    close(fd);                                    // now T2's clusters are freed
    check(unlink("T3.TMP") == 0, "unlink T3.TMP");

    // 3. two opens of one file share its size (the open-file table)
    int a = open("T4.TMP", O_RDWR | O_CREAT | O_TRUNC);
    int b = open("T4.TMP", O_RDONLY);
    check(a >= 0 && b >= 0, "open T4.TMP twice");
    check(write(a, big, 100) == 100, "write 100 bytes through the first");
    check(read_all(b, back, sizeof(back)) == 100 && memcmp(back, big, 100) == 0,
          "...the second sees all 100");
    int d = open("T4.TMP", O_RDONLY);             // offset 0, file is 100 bytes
    int c = open("T4.TMP", O_WRONLY | O_TRUNC);   // a third open empties it
    check(d >= 0 && c >= 0, "open it again, and truncate it with O_TRUNC");
    check(read(d, back, 100) == 0, "...an earlier open sees it empty (no stale data)");
    check(write(a, "x", 1) == -1 && errno == EINVAL,
          "...writing at the old offset 100 is refused (no holes)");
    close(c); close(d);

    // 4. O_APPEND through two fds lands at the shared end
    int p = open("T5.TMP", O_WRONLY | O_CREAT | O_TRUNC | O_APPEND);
    int q = open("T5.TMP", O_WRONLY | O_APPEND);
    check(write(p, "ab", 2) == 2 && write(q, "cd", 2) == 2 && write(p, "ef", 2) == 2,
          "append ab / cd / ef through two fds");
    close(p); close(q);
    fd = open("T5.TMP", O_RDONLY);
    long n = read_all(fd, back, sizeof(back));
    close(fd);
    check(n == 6 && memcmp(back, "abcdef", 6) == 0, "...file reads abcdef");

    // 5. errors
    check(unlink("/") == -1 && errno == EISDIR, "unlink \"/\" (EISDIR)");
    check(unlink((const char*)0x10) == -1 && errno == EFAULT, "unlink a bad pointer (EFAULT)");

    // clean up
    close(a); close(b);
    int gone = unlink("T4.TMP") == 0 && unlink("T5.TMP") == 0;
    check(gone && !listed("T4.TMP") && !listed("T5.TMP"), "clean up T4.TMP and T5.TMP");

    printf("[rmtest] %d check(s) failed\n", failures);
    return failures;
}