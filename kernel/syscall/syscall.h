#ifndef SYSCALL_H
#define SYSCALL_H

#include<stdint.h>

#define SYS_WRITE 1
#define SYS_EXIT 2
#define SYS_OPEN 3
#define SYS_READ 4
#define SYS_CLOSE 5
#define SYS_BRK 6
#define SYS_GETPID 7
#define SYS_SLEEP 8
#define SYS_UPTIME 9
#define SYS_TIME 10
#define SYS_SPAWN 11
#define SYS_WAIT 12
#define SYS_READDIR 13
#define SYS_UNLINK 14

#define O_RDONLY    0         // open() access modes (Linux values)
#define O_WRONLY    1
#define O_RDWR      2
#define O_ACCMODE   3         // mask for the three above
#define O_CREAT     0x40      // create the file if it doesn't exist
#define O_EXCL      0x80      // with O_CREAT: fail with EEXIST if it does
#define O_TRUNC     0x200     // cut an existing file to 0 bytes (needs write access)
#define O_APPEND    0x400     // every write() goes to the end of the file

#define O_DIRECTORY 0x10000   // fail with ENOTDIR unless it's a directory (Linux value)

// What SYS_READDIR fills in. Must match struct dirent in
// userland/libc/include/dirent.h byte for byte.
struct dirent_abi {
    uint32_t size;          // file size in bytes (0 for a directory)
    uint8_t  type;          // DT_REG or DT_DIR
    uint8_t  pad[3];
    char     name[56];      // NUL-terminated
};
#define DT_DIR 4            // d_type values (same as Linux)
#define DT_REG 8

// Error codes, returned to user programs as negative numbers (Linux style).
#define EBADF 9
#define EFAULT 14       // bad address
#define EINVAL 22       // invalid argument
#define ENOENT 2        // no such file
#define EIO 5           // disk error
#define ENOMEM 12       // out of memory
#define ENFILE 23       // too many open files in the whole system
#define EMFILE 24       // too many open files (fd table full)
#define ENAMETOOLONG 36 // path too long
#define ENOSYS 38       // no such syscall / not implemented

void syscall_init(void);

#endif