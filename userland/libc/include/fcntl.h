#ifndef _FCNTL_H
#define _FCNTL_H

#define O_RDONLY 0
#define O_DIRECTORY 0x10000     // fail with ENOTDIR unless path is a directory

int open(const char* path, int flags);

#endif