#ifndef _SIGNAL_H
#define _SIGNAL_H

// Signal numbers (Linux values). There is no signal delivery yet: they only
// say why the kernel killed a program (see WTERMSIG in <sys/wait.h>).
#define SIGILL   4      // invalid instruction
#define SIGFPE   8      // math error, e.g. divide by zero
#define SIGSEGV 11      // bad memory access

#endif