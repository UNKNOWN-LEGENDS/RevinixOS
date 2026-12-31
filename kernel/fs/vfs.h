#ifndef VFS_H
#define VFS_H
#include <stdint.h>
#include "fat32.h"

struct vfs_file;   // forward decl
struct vfs_node;   // shared state of a file programs have open (vfs.c)

// Per-filesystem operations. Today only FAT32 fills this in; a second
// filesystem would provide its own table and callers wouldn't change.
struct vfs_ops {
    int (*read)(struct vfs_file* f, uint8_t* buf, uint32_t buf_size);
    int (*read_at)(struct vfs_file* f, uint32_t offset, uint8_t* buf, uint32_t n);
    int (*write_at)(struct vfs_file* f, uint32_t offset, const uint8_t* buf, uint32_t n);
};

// An open-file handle (kernel-internal; not a userspace fd yet).
struct vfs_file {
    const struct vfs_ops* ops;   // dispatch table for this file's filesystem
    uint32_t size;               // file size in bytes
    int valid;                   // 0 until vfs_open succeeds
    // backend-specific location; for FAT32, the start cluster:
    struct fat32_file fat;
    // While a program has the file open: the one copy of its state that all
    // its opens share (see vfs_hold). NULL for the kernel's own quick reads.
    struct vfs_node* node;
};

// Mount the (single) filesystem the VFS serves. Call once at boot.
void vfs_mount(const struct fat32_fs* fs);

// 1 if a filesystem is mounted, 0 otherwise.
int vfs_is_mounted(void);

// Open a file by bare name in the mounted filesystem's root.
// Returns 0 and fills *out on success; -1 if not found / not mounted.
int vfs_open(const char* name, struct vfs_file* out);

// Read up to buf_size bytes of the open file into buf.
// Returns bytes read, or -1 on error. Dispatches through out->ops.
int vfs_read(struct vfs_file* f, uint8_t* buf, uint32_t buf_size);

// Read up to n bytes starting at byte `offset`. Returns bytes read (0 at end
// of file) or -1 on error.
int vfs_read_at(struct vfs_file* f, uint32_t offset, uint8_t* buf, uint32_t n);

// Write n bytes at byte `offset` (at most the file's size), growing the file
// if needed. Returns n or -errno. f->size follows the file as it grows.
int vfs_write_at(struct vfs_file* f, uint32_t offset, const uint8_t* buf, uint32_t n);

// Create an empty file and open it into *out. Returns 0 or -errno
// (-EEXIST, -EINVAL, -ENAMETOOLONG, -ENOSPC, -EIO).
int vfs_create(const char* name, struct vfs_file* out);

// Cut an open file to 0 bytes, freeing its space. Returns 0 or -1.
int vfs_truncate(struct vfs_file* f);

// Join the table of open files: from now on f shares its size and clusters
// with every other open of the same file. Returns 0, or -1 if the table is full.
int vfs_hold(struct vfs_file* f);

// Leave it again (on close). The last close of a deleted file frees its clusters.
void vfs_release(struct vfs_file* f);

// The file's current size, as all opens of it see it.
uint32_t vfs_size(struct vfs_file* f);

// Delete the file `name`. If programs still have it open it lives on without
// a name, and its space is freed at the last close (as on Unix).
// Returns 0, or -ENOENT, -EISDIR, -EIO.
int vfs_unlink(const char* name);

// The index-th entry of the mounted filesystem's root directory. Returns 1
// and fills *out, 0 past the last entry, -1 on error / nothing mounted.
int vfs_readdir(uint32_t index, struct fat32_entry* out);

#endif