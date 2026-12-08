// shell.c - rsh, the RevinixOS user-space shell.
//
// Reads a line, splits it into words, and either runs a builtin or starts
// the program NAME.ELF from the disk with the other words as its arguments,
// then waits for it and says how it ended. Everything goes through
// syscalls: this is an ordinary program, and a crash here can't take the
// kernel down with it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>

#define LINE_MAX  256
#define ARGS_MAX  32            // the kernel's limit (USER_ARGS_MAX)
#define NAME_MAX  64            // "NAME.ELF" plus room

// Split `line` into words, in place. Spaces and tabs separate words;
// "double quotes" keep spaces inside one word (the quotes are removed).
// argv[] gets the words and a NULL after them. Returns the word count,
// -1 if there are more than `max` words, -2 for a missing closing quote.
static int split_words(char* line, char** argv, int max) {
    int argc = 0;
    char* p = line;
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;            // skip separators
        if (*p == '\0') break;
        if (argc == max) return -1;

        char* out = p;                                  // quotes are removed by
        argv[argc++] = p;                               // copying the word down
        int quoted = 0;
        while (*p && (quoted || (*p != ' ' && *p != '\t'))) {
            if (*p == '"') { quoted = !quoted; p++; continue; }
            *out++ = *p++;
        }
        if (quoted) return -2;
        if (*p) p++;                                    // step over the separator
        *out = '\0';                                    // end the word
    }
    argv[argc] = 0;
    return argc;
}

// How a child ended, said the way Unix shells say it. Quiet on exit code 0.
static void report(const char* name, int status) {
    if (WIFSIGNALED(status)) {
        int sig = WTERMSIG(status);
        const char* what = (sig == SIGSEGV) ? "Segmentation fault"
                         : (sig == SIGILL)  ? "Illegal instruction"
                         : (sig == SIGFPE)  ? "Floating point exception"
                         :                    "Killed";
        printf("rsh: %s: %s (signal %d)\n", name, what, sig);
    } else if (WEXITSTATUS(status) != 0) {
        printf("rsh: %s: exit code %d\n", name, WEXITSTATUS(status));
    }
}

// Start argv[0] as a program and wait for it. "ls" means LS.ELF; a name
// with a dot in it ("README.TXT", "hello.elf") is used as it is.
static void run_program(char** argv) {
    char path[NAME_MAX];
    size_t n = strlen(argv[0]);
    if (n + 5 > sizeof(path)) {
        printf("rsh: %s: name too long\n", argv[0]);
        return;
    }
    strcpy(path, argv[0]);
    if (!strchr(path, '.')) strcpy(path + n, ".ELF");

    pid_t pid = spawnv(path, argv);
    if (pid < 0) {
        if (errno == ENOENT)
            printf("rsh: %s: command not found\n", argv[0]);
        else
            printf("rsh: %s: %s\n", argv[0], strerror(errno));
        return;
    }
    int status;
    if (waitpid(pid, &status, 0) != pid) {
        printf("rsh: waitpid: %s\n", strerror(errno));
        return;
    }
    report(argv[0], status);
}

static void help(void) {
    printf("rsh - the RevinixOS shell\n"
           "  help              this text\n"
           "  echo WORDS...     print the words\n"
           "  exit [CODE]       leave the shell\n"
           "  NAME [ARGS...]    run NAME.ELF from the disk, e.g. ls, kid, args a \"b c\"\n");
}

int main(void) {
    printf("rsh: RevinixOS shell, pid %d. Type 'help'.\n", getpid());

    char line[LINE_MAX];
    char* argv[ARGS_MAX + 1];
    for (;;) {
        printf("rsh> ");
        long n = read(0, line, sizeof(line) - 1);
        if (n <= 0) return 0;                           // no more input
        line[n] = '\0';
        if (n > 0 && line[n - 1] == '\n') line[n - 1] = '\0';

        int argc = split_words(line, argv, ARGS_MAX);
        if (argc == -1) { printf("rsh: too many words (max %d)\n", ARGS_MAX); continue; }
        if (argc == -2) { printf("rsh: missing closing \"\n"); continue; }
        if (argc == 0)  continue;                       // empty line

        if (strcmp(argv[0], "exit") == 0) {
            return (argc > 1) ? atoi(argv[1]) : 0;
        } else if (strcmp(argv[0], "help") == 0) {
            help();
        } else if (strcmp(argv[0], "echo") == 0) {
            for (int i = 1; i < argc; i++) printf(i > 1 ? " %s" : "%s", argv[i]);
            printf("\n");
        } else {
            run_program(argv);
        }
    }
}