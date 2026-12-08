#ifndef _DIRENT_H
#define _DIRENT_H

#define DT_DIR 4                 // d_type: a directory
#define DT_REG 8                 // d_type: a regular file

// One directory entry. The layout is what the kernel's SYS_READDIR fills in
// (struct dirent_abi in kernel/syscall/syscall.h): keep them identical.
struct dirent {
    unsigned int  d_size;        // RevinixOS extra: size in bytes (0 for directories)
    unsigned char d_type;        // DT_REG or DT_DIR
    unsigned char d_pad[3];
    char          d_name[56];    // "NAME.EXT"
};

typedef struct {
    int           fd;
    struct dirent ent;           // readdir() returns a pointer to this
} DIR;

// Only the root directory exists for now: "/" (or ".").
DIR*           opendir(const char* path);
// The next entry, or NULL: at the end (errno unchanged) or on error (errno set).
struct dirent* readdir(DIR* dir);
int            closedir(DIR* dir);

#endif