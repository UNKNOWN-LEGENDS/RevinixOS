// argtest.c - passing arguments to programs: spawnv(path, argv).
// Starts ARGS.ELF (prints its arguments, exits with argc) in different ways.
// Exit code = number of failed checks.
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/wait.h>

static int failures = 0;

static void check(int ok, const char* what) {
    printf("[argtest] %-40s %s\n", what, ok ? "ok" : "FAILED");
    if (!ok) failures++;
}

// Start ARGS.ELF with argv and wait for it: its exit code (= its argc),
// or -1 if it could not be started.
static int run_args(char* const argv[]) {
    pid_t pid = spawnv("ARGS.ELF", argv);
    if (pid < 0) return -1;
    int status;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -2;
}

int main(int argc, char** argv) {
    // 1. we got arguments ourselves: the kernel shell passes our name
    printf("[argtest] I was started as \"%s\"\n", argv[0]);
    check(argc == 1 && argv[1] == 0, "my own argc is 1, argv[1] is NULL");

    // 2. spawn() without argv: argv = { path }
    pid_t pid = spawn("ARGS.ELF");
    int status;
    waitpid(pid, &status, 0);
    check(WEXITSTATUS(status) == 1, "spawn(): argc 1");

    // 3. real arguments, including spaces and an empty one
    char* a3[] = { "args", "hello", "world with spaces", 0 };
    check(run_args(a3) == 3, "three arguments arrive intact");
    char* a4[] = { "args", "", 0 };
    check(run_args(a4) == 2, "an empty argument still counts");

    // 4. the limits: 32 arguments, 2048 bytes
    static char* many[34];
    for (int i = 0; i < 33; i++) many[i] = "x";
    many[32] = 0;
    check(run_args(many) == 32, "32 arguments is the maximum");
    many[32] = "x"; many[33] = 0;
    check(spawnv("ARGS.ELF", many) == -1 && errno == E2BIG, "33 arguments refused (E2BIG)");

    static char big[3000];
    memset(big, 'a', sizeof(big) - 1);
    char* a5[] = { "args", big, 0 };
    check(spawnv("ARGS.ELF", a5) == -1 && errno == E2BIG, "3000-byte argument refused (E2BIG)");

    // 5. bad input must fail cleanly
    char* empty[] = { 0 };
    check(spawnv("ARGS.ELF", empty) == -1 && errno == EINVAL, "empty argv refused (EINVAL)");
    volatile unsigned long bad_addr = 0x10;     // volatile: so gcc doesn't warn about it
    check(spawnv("ARGS.ELF", (char**)bad_addr) == -1 && errno == EFAULT, "argv at a bad address (EFAULT)");
    char* bad[] = { "args", (char*)0x10, 0 };
    check(spawnv("ARGS.ELF", bad) == -1 && errno == EFAULT, "argument at a bad address (EFAULT)");
    char* kern[] = { "args", (char*)0xFFFF800000000000, 0 };
    check(spawnv("ARGS.ELF", kern) == -1 && errno == EFAULT, "argument in the kernel (EFAULT)");
    check(wait(0) == -1 && errno == ECHILD, "nothing was started by mistake");

    printf("[argtest] %d check(s) failed\n", failures);
    return failures;
}