#ifndef _SYS_WAIT_H
#define _SYS_WAIT_H
#include <unistd.h>

// Wait for child `pid` (-1 = any child) to exit, then return its pid.
// options must be 0 for now. Fails with ECHILD if there's no such child.
pid_t waitpid(pid_t pid, int* status, int options);
pid_t wait(int* status);                 // = waitpid(-1, status, 0)

// Decoding *status (same layout as Linux):
#define WIFEXITED(s)    (((s) & 0x7F) == 0)    // it called exit() / returned from main
#define WEXITSTATUS(s)  (((s) >> 8) & 0xFF)    // ... with this code (0-255)
#define WIFSIGNALED(s)  (((s) & 0x7F) != 0)    // it was killed (by a CPU fault)
#define WTERMSIG(s)     ((s) & 0x7F)           // ... this signal, see <signal.h>

#endif