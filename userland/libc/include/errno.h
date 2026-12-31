#ifndef _ERRNO_H
#define _ERRNO_H

// Set by a failing libc call (which then returns -1), like every C library.
extern int errno;

#define ENOENT        2
#define EIO           5
#define ENOEXEC       8
#define E2BIG         7
#define EBADF         9
#define ECHILD       10
#define EAGAIN       11
#define ENOMEM       12
#define EFAULT       14
#define EEXIST       17
#define ENOTDIR      20
#define EISDIR       21
#define EINVAL       22
#define ENFILE       23
#define EMFILE       24
#define EFBIG        27
#define ENOSPC       28
#define ENAMETOOLONG 36
#define ENOSYS       38

#endif