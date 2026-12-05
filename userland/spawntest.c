// spawntest.c - starting programs and waiting for them: spawn, waitpid, wait.
// Uses KID.ELF (exits with its pid) and FAULTTST.ELF (crashes on purpose).
// Exit code = number of failed checks.
#include <stdio.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>

static int failures = 0;

static void check(int ok, const char* what) {
    printf("[spawntest] %-38s %s\n", what, ok ? "ok" : "FAILED");
    if (!ok) failures++;
}

int main(void) {
    int status = 0;

    // 1. one child: spawn it, wait for it, read its exit code
    pid_t kid = spawn("KID.ELF");
    check(kid > 0 && kid != getpid(), "spawn() returns a new pid");
    check(waitpid(kid, &status, 0) == kid, "waitpid() returns that pid");
    check(WIFEXITED(status) && WEXITSTATUS(status) == (kid & 0xFF), "exit code comes back");
    check(waitpid(kid, &status, 0) == -1 && errno == ECHILD, "can't wait for it twice (ECHILD)");

    // 2. a child that crashes is reported as killed, not as exited
    pid_t bad = spawn("faulttst.elf");          // lowercase works too
    check(bad > 0, "spawn() a program that crashes");
    check(waitpid(bad, &status, 0) == bad, "waitpid() still returns");
    check(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV, "it was killed by SIGSEGV");

    // 3. three at once, collected with wait() in whatever order they finish
    pid_t kids[3];
    for (int i = 0; i < 3; i++) kids[i] = spawn("KID.ELF");
    check(kids[0] > 0 && kids[1] > 0 && kids[2] > 0, "spawn() three children");
    int got = 0, codes_ok = 1;
    for (int i = 0; i < 3; i++) {
        pid_t p = wait(&status);
        printf("[spawntest] wait() -> pid %d, exit code %d\n", p, WEXITSTATUS(status));
        if (p == kids[0] || p == kids[1] || p == kids[2]) got++;
        if (!WIFEXITED(status) || WEXITSTATUS(status) != (p & 0xFF)) codes_ok = 0;
    }
    check(got == 3 && codes_ok, "wait() collects all three");
    check(wait(&status) == -1 && errno == ECHILD, "no children left (ECHILD)");

    // 4. things that must fail
    check(spawn("NOPE.ELF") == -1 && errno == ENOENT, "spawn() a missing file (ENOENT)");
    check(spawn("README.TXT") == -1 && errno == ENOEXEC, "spawn() a text file (ENOEXEC)");
    check(spawn((const char*)0x10) == -1 && errno == EFAULT, "spawn() a bad pointer (EFAULT)");
    check(waitpid(0, &status, 0) == -1 && errno == ECHILD, "waitpid() the boot task (ECHILD)");
    check(waitpid(getpid(), &status, 0) == -1 && errno == ECHILD, "waitpid() myself (ECHILD)");
    pid_t k2 = spawn("KID.ELF");
    check(waitpid(k2, (int*)0xFFFF800000000000, 0) == -1 && errno == EFAULT,
          "waitpid() a kernel pointer (EFAULT)");
    check(waitpid(k2, 0, 0) == k2, "...and the child is still there");

    // 5. a child we never wait for: it outlives us, the kernel cleans it up
    pid_t orphan = spawn("KID.ELF");
    printf("[spawntest] leaving pid %d behind as an orphan\n", orphan);

    printf("[spawntest] %d check(s) failed\n", failures);
    return failures;
}