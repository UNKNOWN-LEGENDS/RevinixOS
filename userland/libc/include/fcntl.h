#ifndef _FCNTL_H
#define _FCNTL_H

#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR   2
#define O_CREAT  0x40           // create the file if it doesn't exist
#define O_EXCL   0x80           // with O_CREAT: fail with EEXIST if it does
#define O_TRUNC  0x200          // cut an existing file to 0 bytes
#define O_APPEND 0x400          // every write() goes to the end of the file
#define O_DIRECTORY 0x10000     // fail with ENOTDIR unless path is a directory

int open(const char* path, int flags);

#endif