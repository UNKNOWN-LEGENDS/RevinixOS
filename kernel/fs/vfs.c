#include "vfs.h"
#include "../kprintf.h"
#include "../../userland/libc/include/errno.h"

// The single mounted filesystem. A registration table would replace this
// when a second filesystem type is added (tracked debt).
static struct fat32_fs mounted_fs;
static int             mounted = 0;

// ---- the table of open files ----
// Every file that programs have open is in here once, however many fds
// point at it: the one copy of where its data is and how big it is. Without
// it each open kept its own copy, so after one program truncated a file
// another could still read its old clusters - which may belong to some
// other file by then.
struct vfs_node {
    struct fat32_file fat;     // start cluster, size, where the directory entry is
    int refs;                  // opens using it; 0 = slot unused
    int unlinked;              // deleted while open: free the clusters at the last close
};
#define VFS_NODES 32
static struct vfs_node nodes[VFS_NODES];

// Before an operation: take the shared state. After: put it back.
static void pull(struct vfs_file* f) {
    if (f->node) f->fat = f->node->fat;
    f->size = f->fat.size;
}
static void push(struct vfs_file* f) {
    if (f->node) f->node->fat = f->fat;
    f->size = f->fat.size;
}

// --- FAT32 backend: the concrete implementation behind the ops table ---
static int fat32_backend_read(struct vfs_file* f, uint8_t* buf, uint32_t buf_size) {
    return fat32_read_file(&mounted_fs, &f->fat, buf, buf_size);
}
static int fat32_backend_read_at(struct vfs_file* f, uint32_t offset, uint8_t* buf, uint32_t n) {
    return fat32_read_at(&mounted_fs, &f->fat, offset, buf, n);
}
static int fat32_backend_write_at(struct vfs_file* f, uint32_t offset, const uint8_t* buf, uint32_t n) {
    int r = fat32_write_at(&mounted_fs, &f->fat, offset, buf, n);
    f->size = f->fat.size;                  // the file may have grown
    return r;
}
static const struct vfs_ops fat32_ops = {
    .read     = fat32_backend_read,
    .read_at  = fat32_backend_read_at,
    .write_at = fat32_backend_write_at,
};

void vfs_mount(const struct fat32_fs* fs) {
    mounted_fs = *fs;     // copy the geometry in
    mounted = 1;
}

int vfs_is_mounted(void) {
    return mounted;
}

int vfs_open(const char* name, struct vfs_file* out) {
    out->valid = 0;
    out->node = 0;
    if (!mounted) { kprintf("vfs: no filesystem mounted\n"); return -1; }

    if (fat32_find(&mounted_fs, name, &out->fat) != 0)
        return -1;                    // not found

    out->ops   = &fat32_ops;          // wire this handle to the FAT32 backend
    out->size  = out->fat.size;
    out->valid = 1;
    return 0;
}

int vfs_read(struct vfs_file* f, uint8_t* buf, uint32_t buf_size) {
    if (!f->valid || !f->ops || !f->ops->read) return -1;
    pull(f);
    return f->ops->read(f, buf, buf_size);   // dispatch — no mention of FAT32 here
}

int vfs_read_at(struct vfs_file* f, uint32_t offset, uint8_t* buf, uint32_t n) {
    if (!f->valid || !f->ops || !f->ops->read_at) return -1;
    pull(f);
    return f->ops->read_at(f, offset, buf, n);
}

int vfs_write_at(struct vfs_file* f, uint32_t offset, const uint8_t* buf, uint32_t n) {
    if (!f->valid || !f->ops || !f->ops->write_at) return -1;
    pull(f);
    int r = f->ops->write_at(f, offset, buf, n);
    push(f);                            // others see the new size and clusters
    return r;
}

int vfs_create(const char* name, struct vfs_file* out) {
    out->valid = 0;
    out->node = 0;
    if (!mounted) return -1;
    int r = fat32_create(&mounted_fs, name, &out->fat);
    if (r != 0) return r;
    out->ops   = &fat32_ops;
    out->size  = 0;
    out->valid = 1;
    return 0;
}

int vfs_truncate(struct vfs_file* f) {
    if (!f->valid) return -1;
    pull(f);
    int r = fat32_truncate(&mounted_fs, &f->fat);
    push(f);
    return r == 0 ? 0 : -1;
}

// The open of the file whose directory entry is at (lba, off), if any.
static struct vfs_node* find_node(uint32_t lba, uint32_t off) {
    for (int i = 0; i < VFS_NODES; i++)
        if (nodes[i].refs > 0 && !nodes[i].unlinked &&
            nodes[i].fat.dir_lba == lba && nodes[i].fat.dir_off == off)
            return &nodes[i];
    return 0;
}

int vfs_hold(struct vfs_file* f) {
    struct vfs_node* n = find_node(f->fat.dir_lba, f->fat.dir_off);
    if (!n) {                                       // first open: take a free slot
        for (int i = 0; i < VFS_NODES && !n; i++)
            if (nodes[i].refs == 0) n = &nodes[i];
        if (!n) return -1;
        n->fat = f->fat;
        n->unlinked = 0;
    }
    n->refs++;
    f->node = n;
    pull(f);                                        // someone may have changed it
    return 0;
}

void vfs_release(struct vfs_file* f) {
    struct vfs_node* n = f->node;
    if (!n) return;
    f->node = 0;
    if (--n->refs == 0 && n->unlinked)              // last close of a deleted file:
        fat32_free_chain(&mounted_fs, n->fat.start_cluster);   // now its space goes
}

uint32_t vfs_size(struct vfs_file* f) {
    pull(f);
    return f->size;
}

int vfs_unlink(const char* name) {
    if (!mounted) return -EIO;
    struct fat32_file file;
    if (fat32_find(&mounted_fs, name, &file) != 0) return -ENOENT;

    // Name first, space second (a crash in between: lost clusters, never
    // a name pointing at free space).
    struct vfs_node* n = find_node(file.dir_lba, file.dir_off);
    if (n) file = n->fat;                           // the open copy is the current one
    int r = fat32_remove_entry(&mounted_fs, &file);
    if (r != 0) return r;
    if (n) {                                        // still open: keep the clusters
        n->fat = file;                              //   (dir_lba is now 0)
        n->unlinked = 1;
        return 0;
    }
    return fat32_free_chain(&mounted_fs, file.start_cluster) == 0 ? 0 : -EIO;
}

int vfs_readdir(uint32_t index, struct fat32_entry* out) {
    if (!mounted) return -1;
    return fat32_dir_entry(&mounted_fs, index, out);
}