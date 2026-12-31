// crtest.c - creating and emptying files: open() with O_CREAT, O_EXCL, O_TRUNC.
// Safe to run again and again: the first run creates the files, later runs
// find them and empty them (O_TRUNC) before writing the same bytes again.
// Exit code = number of failed checks.
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>

static int failures = 0;

static void check(int ok, const char* what) {
    printf("[crtest] %-46s %s\n", what, ok ? "ok" : "FAILED");
    if (!ok) failures++;
}

#define BIG 10000                      // ~20 clusters of 512 bytes
static unsigned char big[BIG], back[BIG + 100];

static long slurp(const char* name, unsigned char* buf, long max) {
    int fd = open(name, O_RDONLY);
    if (fd < 0) return -1;
    long total = 0, n;
    while (total < max && (n = read(fd, buf + total, max - total)) > 0) total += n;
    close(fd);
    return total;
}

// Size of `name` as the directory listing reports it, or -1 if not listed.
static long listed_size(const char* name) {
    DIR* d = opendir("/");
    struct dirent* e;
    long size = -1;
    while ((e = readdir(d)) != 0)
        if (strcmp(e->d_name, name) == 0) size = e->d_size;
    closedir(d);
    return size;
}

int main(void) {
    for (int i = 0; i < BIG; i++) big[i] = (unsigned char)(i * 13 + 1);

    // 1. create MADE.TXT (or, on later runs, empty it) and fill it
    long before = listed_size("MADE.TXT");
    printf("[crtest] MADE.TXT %s\n", before < 0 ? "doesn't exist yet: creating it"
                                               : "exists from a previous run: emptying it");
    int fd = open("MADE.TXT", O_WRONLY | O_CREAT | O_TRUNC);
    check(fd >= 0, "open(MADE.TXT, O_WRONLY|O_CREAT|O_TRUNC)");
    check(listed_size("MADE.TXT") == 0, "it is listed, with 0 bytes");
    check(write(fd, big, BIG) == BIG, "write 10000 bytes into it");
    close(fd);
    check(slurp("MADE.TXT", back, sizeof(back)) == BIG && memcmp(back, big, BIG) == 0,
          "...they read back the same");
    check(listed_size("MADE.TXT") == BIG, "listed size is 10000");

    // 2. O_EXCL: "it must be new"
    check(open("MADE.TXT", O_WRONLY | O_CREAT | O_EXCL) == -1 && errno == EEXIST,
          "O_CREAT|O_EXCL on an existing file (EEXIST)");

    // 3. O_CREAT without O_TRUNC leaves an existing file alone
    fd = open("MADE.TXT", O_WRONLY | O_CREAT);
    close(fd);
    check(listed_size("MADE.TXT") == BIG, "O_CREAT alone keeps the contents");

    // 4. O_TRUNC empties it and frees its clusters
    fd = open("MADE.TXT", O_RDWR | O_TRUNC);
    check(fd >= 0 && read(fd, back, 10) == 0, "O_TRUNC: file is empty");
    check(write(fd, "short\n", 6) == 6, "...and can be written again");
    close(fd);
    check(slurp("MADE.TXT", back, sizeof(back)) == 6 && memcmp(back, "short\n", 6) == 0,
          "...now 6 bytes: short");

    // 5. lowercase names are stored uppercase (FAT short names)
    fd = open("lower.txt", O_WRONLY | O_CREAT | O_TRUNC);
    check(fd >= 0 && write(fd, "x", 1) == 1, "create lower.txt");
    close(fd);
    check(listed_size("LOWER.TXT") == 1, "...it is listed as LOWER.TXT");

    // 6. enough new files that the root directory needs another cluster
    int made = 0;
    for (int i = 0; i < 20; i++) {
        char name[16];
        snprintf(name, sizeof(name), "F%02d.TMP", i);
        fd = open(name, O_WRONLY | O_CREAT | O_TRUNC);
        if (fd >= 0 && write(fd, name, 7) == 7) made++;
        close(fd);
    }
    int listed = 0;
    for (int i = 0; i < 20; i++) {
        char name[16];
        snprintf(name, sizeof(name), "F%02d.TMP", i);
        if (listed_size(name) == 7) listed++;
    }
    check(made == 20 && listed == 20, "20 more files, all listed (directory grows)");

    // 7. names FAT can't store, and flags that make no sense
    check(open("BAD NAME.TXT", O_WRONLY | O_CREAT) == -1 && errno == EINVAL, "a space in the name (EINVAL)");
    check(open("A*B.TXT", O_WRONLY | O_CREAT) == -1 && errno == EINVAL, "a '*' in the name (EINVAL)");
    check(open("A.B.C", O_WRONLY | O_CREAT) == -1 && errno == EINVAL, "two dots (EINVAL)");
    check(open("TOOLONGNAME.TXT", O_WRONLY | O_CREAT) == -1 && errno == ENAMETOOLONG,
          "9-character name (ENAMETOOLONG)");
    check(open("A.TEXT", O_WRONLY | O_CREAT) == -1 && errno == ENAMETOOLONG,
          "4-character extension (ENAMETOOLONG)");
    check(open("MADE.TXT", O_RDONLY | O_TRUNC) == -1 && errno == EINVAL,
          "O_TRUNC on a read-only open (EINVAL)");
    check(open("/", O_WRONLY | O_CREAT) == -1 && errno == EISDIR, "create \"/\" (EISDIR)");
    check(open("NOPE.TXT", O_RDONLY) == -1 && errno == ENOENT, "no O_CREAT: still ENOENT");

    printf("[crtest] %d check(s) failed\n", failures);
    return failures;
}