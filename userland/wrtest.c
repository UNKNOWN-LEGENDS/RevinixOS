// wrtest.c - writing to existing files: open(O_WRONLY / O_RDWR / O_APPEND)
// and write(). Uses SCRATCH.DAT (starts empty) and NOTES.TXT (one line).
// Safe to run again and again: SCRATCH.DAT gets the same bytes every time,
// NOTES.TXT gets one more line per run (that's the persistence check).
// Exit code = number of failed checks.
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

static int failures = 0;

static void check(int ok, const char* what) {
    printf("[wrtest] %-44s %s\n", what, ok ? "ok" : "FAILED");
    if (!ok) failures++;
}

#define BIG 5000                       // spans ~10 clusters of 512 bytes
static unsigned char big[BIG], back[BIG + 100];

// Read a whole file into buf (at most max bytes). Returns its length or -1.
static long slurp(const char* name, unsigned char* buf, long max) {
    int fd = open(name, O_RDONLY);
    if (fd < 0) return -1;
    long total = 0, n;
    while (total < max && (n = read(fd, buf + total, max - total)) > 0) total += n;
    close(fd);
    return total;
}

int main(void) {
    for (int i = 0; i < BIG; i++) big[i] = (unsigned char)(i * 7 + 3);

    // 1. write into SCRATCH.DAT from the start, then 5000 more bytes after it
    int fd = open("SCRATCH.DAT", O_RDWR);
    check(fd >= 0, "open(SCRATCH.DAT, O_RDWR)");
    check(write(fd, "0123456789", 10) == 10, "write 10 bytes");
    check(write(fd, big, BIG) == BIG, "write 5000 more (new clusters)");
    close(fd);

    long len = slurp("SCRATCH.DAT", back, sizeof(back));
    printf("[wrtest] SCRATCH.DAT is now %ld bytes\n", len);
    check(len == 10 + BIG, "size is 5010");
    check(memcmp(back, "0123456789", 10) == 0 && memcmp(back + 10, big, BIG) == 0,
          "every byte reads back the same");

    // 2. overwrite in the middle: read 3 bytes, then write 2 -> "012ab56789"
    fd = open("SCRATCH.DAT", O_RDWR);
    char tmp[4];
    read(fd, tmp, 3);
    check(write(fd, "ab", 2) == 2, "overwrite 2 bytes at offset 3");
    close(fd);
    len = slurp("SCRATCH.DAT", back, sizeof(back));
    check(len == 10 + BIG && memcmp(back, "012ab56789", 10) == 0, "...file reads 012ab56789, same size");

    // 3. O_APPEND: add a numbered line to NOTES.TXT
    len = slurp("NOTES.TXT", back, sizeof(back) - 1);
    int lines = 0;
    for (long i = 0; i < len; i++) if (back[i] == '\n') lines++;
    char line[64];
    int n = snprintf(line, sizeof(line), "wrtest run %d\n", lines);
    fd = open("NOTES.TXT", O_WRONLY | O_APPEND);
    check(fd >= 0 && write(fd, line, n) == n, "append a line to NOTES.TXT");
    close(fd);
    long len2 = slurp("NOTES.TXT", back, sizeof(back) - 1);
    back[len2 > 0 ? len2 : 0] = 0;
    check(len2 == len + n && strcmp((char*)back + len, line) == 0, "...it's at the end");
    printf("[wrtest] NOTES.TXT now has %d lines\n", lines + 1);

    // 4. things that must fail - and leave the file alone
    fd = open("SCRATCH.DAT", O_RDONLY);
    check(write(fd, "x", 1) == -1 && errno == EBADF, "write to a read-only fd (EBADF)");
    close(fd);
    fd = open("SCRATCH.DAT", O_WRONLY);
    check(read(fd, tmp, 1) == -1 && errno == EBADF, "read from a write-only fd (EBADF)");
    check(write(fd, (void*)0x10, 100) == -1 && errno == EFAULT, "write from a bad pointer (EFAULT)");
    check(write(fd, (void*)0xFFFF800000000000, 100) == -1 && errno == EFAULT,
          "write from kernel memory (EFAULT)");
    close(fd);
    len = slurp("SCRATCH.DAT", back, sizeof(back));
    check(len == 10 + BIG && memcmp(back, "012ab56789", 10) == 0, "...and the file is unchanged");
    check(open("/", O_WRONLY) == -1 && errno == EISDIR, "open \"/\" for writing (EISDIR)");
    check(open("NEW.TXT", O_WRONLY) == -1 && errno == ENOENT, "open a missing file (ENOENT)");
    check(open("SCRATCH.DAT", 3) == -1 && errno == EINVAL, "open with mode 3 (EINVAL)");

    printf("[wrtest] %d check(s) failed\n", failures);
    return failures;
}