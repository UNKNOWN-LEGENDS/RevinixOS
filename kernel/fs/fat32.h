#ifndef FAT32_H
#define FAT32_H
#include <stdint.h>
#include "../drivers/block.h"

#define FAT32_EOC 0x0FFFFFF8

// The parts of the FAT32 boot sector (BPB) we care about. Packed: this maps
// directly onto the on-disk bytes of sector 0.
struct fat32_bpb {
    uint8_t  jmp[3];
    uint8_t  oem[8];
    uint16_t bytes_per_sector;     // offset 11
    uint8_t  sectors_per_cluster;  // offset 13
    uint16_t reserved_sectors;     // offset 14  -> FAT region starts here
    uint8_t  num_fats;             // offset 16
    uint16_t root_entry_count;     // offset 17  (0 on FAT32)
    uint16_t total_sectors_16;     // offset 19
    uint8_t  media;                // offset 21
    uint16_t fat_size_16;          // offset 22  (0 on FAT32)
    uint16_t sectors_per_track;    // offset 24
    uint16_t num_heads;            // offset 26
    uint32_t hidden_sectors;       // offset 28
    uint32_t total_sectors_32;     // offset 32
    // FAT32-specific fields follow:
    uint32_t fat_size_32;          // offset 36  sectors per FAT
    uint16_t ext_flags;            // offset 40
    uint16_t fs_version;           // offset 42
    uint32_t root_cluster;         // offset 44  first cluster of root dir (usually 2)
    uint16_t fs_info;              // offset 48
    uint16_t backup_boot_sector;   // offset 50
    uint8_t  reserved[12];         // offset 52
    uint8_t  drive_number;         // offset 64
    uint8_t  reserved1;            // offset 65
    uint8_t  boot_signature;       // offset 66
    uint32_t volume_id;            // offset 67
    uint8_t  volume_label[11];     // offset 71
    uint8_t  fs_type[8];           // offset 82  "FAT32   "
} __attribute__((packed));

// Computed filesystem geometry, filled in by fat32_init().
struct fat32_fs {
    uint32_t fat_start_lba;        // reserved_sectors
    uint32_t data_start_lba;       // fat_start + num_fats*fat_size_32
    uint32_t sectors_per_cluster;
    uint32_t bytes_per_sector;
    uint32_t root_cluster;
    struct block_device* dev;
    uint32_t num_fats;
    uint32_t fat_size;
    uint32_t total_clusters;
    uint32_t fsinfo_lba;
    uint32_t next_free;
};

uint32_t fat32_next_cluster(const struct fat32_fs* fs, uint32_t cluster);

// One 32-byte on-disk directory entry. Packed to match the disk layout.
struct fat32_dirent {
    uint8_t  name[11];        // 8.3, space-padded, no dot (offset 0)
    uint8_t  attr;            // offset 11
    uint8_t  nt_reserved;     // offset 12
    uint8_t  create_tenth;    // offset 13
    uint16_t create_time;     // offset 14
    uint16_t create_date;     // offset 16
    uint16_t access_date;     // offset 18
    uint16_t cluster_hi;      // offset 20  high 16 bits of start cluster
    uint16_t write_time;      // offset 22
    uint16_t write_date;      // offset 24
    uint16_t cluster_lo;      // offset 26  low 16 bits of start cluster
    uint32_t size;            // offset 28  file size in bytes
} __attribute__((packed));

#define FAT_ATTR_LFN         0x0F   // long-filename fragment: skip
#define FAT_ATTR_DIRECTORY   0x10
#define FAT_ATTR_VOLUME_ID   0x08

#define DIRENT_END      0x00   // name[0]: no more entries in this directory
#define DIRENT_DELETED  0xE5   // name[0]: deleted entry, skip

// Debug: read the root directory and print every 8.3 filename found.
void fat32_list_root(const struct fat32_fs* fs);

// One visible entry of the root directory.
struct fat32_entry {
    char     name[13];        // "NAME.EXT", NUL-terminated
    uint8_t  is_dir;          // 1 for a subdirectory
    uint32_t size;            // bytes (0 for a directory)
};

// The index-th visible entry of the root directory (deleted entries, long-
// name fragments and the volume label don't count). Returns 1 and fills
// *out if it exists, 0 if the directory has fewer entries, -1 on a read error.
int fat32_dir_entry(const struct fat32_fs* fs, uint32_t index, struct fat32_entry* out);

// Result of a successful directory lookup.
struct fat32_file {
    uint32_t start_cluster;   // first cluster of the file's data (0 = empty file)
    uint32_t size;            // exact file size in bytes
    uint32_t dir_lba;         // where its directory entry is: sector (0 = deleted)...
    uint32_t dir_off;         // ...and byte offset inside it (to update size etc.)
};

// Find an 8.3 file by name (uppercase "NAME.EXT") in the root directory.
// Returns 0 and fills *out on success; -1 if not found.
int fat32_find(const struct fat32_fs* fs, const char* name, struct fat32_file* out);

// Read a file's contents (located via fat32_find) into `buf`.
// `buf_size` must be >= file->size. Returns bytes read, or -1 on error.
int fat32_read_file(const struct fat32_fs* fs, const struct fat32_file* file, uint8_t* buf, uint32_t buf_size);

// Read up to n bytes starting at byte `offset`. Returns bytes read (0 at end
// of file) or -1 on error.
int fat32_read_at(const struct fat32_fs* fs, const struct fat32_file* file, uint32_t offset, uint8_t* buf, uint32_t n);

// 1 if dev holds a FAT32 volume whose label is exactly `label` (e.g. the
// "REVINIX" that `mkfs.vfat -n REVINIX` writes), 0 otherwise.
int fat32_has_label(struct block_device* dev, const char* label);

// Write n bytes into the file at byte `offset` (at most its current size:
// no holes), allocating and linking new clusters when it grows. Updates
// file->size / start_cluster and the directory entry (size, start cluster,
// modification time). Returns n, or -ENOSPC (disk full), -EFBIG, -EINVAL, -EIO.
int fat32_write_at(struct fat32_fs* fs, struct fat32_file* file,
                   uint32_t offset, const uint8_t* buf, uint32_t n);

// Create an empty file `name` ("NAME.EXT", 8.3 only) in the root directory
// and fill *out for it. Returns 0, or -EEXIST, -EINVAL (bad character),
// -ENAMETOOLONG (not 8.3), -ENOSPC (directory can't grow), -EIO.
int fat32_create(struct fat32_fs* fs, const char* name, struct fat32_file* out);

// Cut the file to 0 bytes and give all its clusters back. Returns 0 or -EIO.
int fat32_truncate(struct fat32_fs* fs, struct fat32_file* file);

// Give a whole cluster chain back, starting at `cluster` (0 = nothing to do).
// Returns 0 or -EIO.
int fat32_free_chain(struct fat32_fs* fs, uint32_t cluster);

// Remove the file's directory entry: it no longer has a name. Its clusters
// are NOT freed here (fat32_free_chain does that), and file->dir_lba becomes
// 0 so nothing writes to the old slot again. Returns 0, -EISDIR or -EIO.
int fat32_remove_entry(struct fat32_fs* fs, struct fat32_file* file);

// Read + validate the boot sector, fill in geometry. Returns 0 on success.
int fat32_init(struct fat32_fs* fs, struct block_device* dev);

#endif