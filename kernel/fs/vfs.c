#include "vfs.h"
#include "../kprintf.h"

// The single mounted filesystem. A registration table would replace this
// when a second filesystem type is added (tracked debt).
static struct fat32_fs mounted_fs;
static int             mounted = 0;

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
    return f->ops->read(f, buf, buf_size);   // dispatch — no mention of FAT32 here
}

int vfs_read_at(struct vfs_file* f, uint32_t offset, uint8_t* buf, uint32_t n) {
    if (!f->valid || !f->ops || !f->ops->read_at) return -1;
    return f->ops->read_at(f, offset, buf, n);
}

int vfs_write_at(struct vfs_file* f, uint32_t offset, const uint8_t* buf, uint32_t n) {
    if (!f->valid || !f->ops || !f->ops->write_at) return -1;
    return f->ops->write_at(f, offset, buf, n);
}

int vfs_create(const char* name, struct vfs_file* out) {
    out->valid = 0;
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
    if (fat32_truncate(&mounted_fs, &f->fat) != 0) return -1;
    f->size = 0;
    return 0;
}

int vfs_readdir(uint32_t index, struct fat32_entry* out) {
    if (!mounted) return -1;
    return fat32_dir_entry(&mounted_fs, index, out);
}