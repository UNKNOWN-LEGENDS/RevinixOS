#include "fat32.h"
#include "../drivers/ata.h"
#include "../kprintf.h"

static void fat32_format_name(const uint8_t name[11], char* out) {
    int o = 0;
    for (int i = 0; i < 8; i++) {           // base name, stop at padding
        if (name[i] == ' ') break;
        out[o++] = name[i];
    }
    if (name[8] != ' ') {                    // extension, only if present
        out[o++] = '.';
        for (int i = 8; i < 11; i++) {
            if (name[i] == ' ') break;
            out[o++] = name[i];
        }
    }
    out[o] = '\0';
}

void fat32_list_root(const struct fat32_fs* fs) {
    kprintf("fat32: root directory listing:\n");

    uint32_t cluster = fs->root_cluster;
    int guard = 0;

    while (cluster >= 2 && cluster < FAT32_EOC) {
        uint32_t lba = fs->data_start_lba + (cluster - 2) * fs->sectors_per_cluster;

        for (uint32_t s = 0; s < fs->sectors_per_cluster; s++) {
            uint8_t sector[ATA_SECTOR_SIZE];
            if (block_read(fs->dev, lba + s, 1, sector) != 0) {
                kprintf("fat32: dir read failed at LBA %d\n", (int)(lba + s));
                return;
            }

            struct fat32_dirent* e = (struct fat32_dirent*)sector;
            for (uint32_t i = 0; i < ATA_SECTOR_SIZE / 32; i++, e++) {
                if (e->name[0] == DIRENT_END) { kprintf("fat32: (end of directory)\n"); return; }
                if (e->name[0] == DIRENT_DELETED) continue;
                if (e->attr == FAT_ATTR_LFN)      continue;
                if (e->attr & FAT_ATTR_VOLUME_ID) continue;

                char pretty[13];
                fat32_format_name(e->name, pretty);
                uint32_t start = ((uint32_t)e->cluster_hi << 16) | e->cluster_lo;
                kprintf("   %s   (cluster %d, %d bytes%s)\n",
                        pretty, (int)start, (int)e->size,
                        (e->attr & FAT_ATTR_DIRECTORY) ? ", dir" : "");
            }
        }

        cluster = fat32_next_cluster(fs, cluster);
        if (++guard > 64) { kprintf("fat32: dir chain guard hit\n"); return; }
    }
}

int fat32_dir_entry(const struct fat32_fs* fs, uint32_t index, struct fat32_entry* out) {
    uint32_t cluster = fs->root_cluster;
    uint32_t seen = 0;
    int guard = 0;

    while (cluster >= 2 && cluster < FAT32_EOC) {
        uint32_t lba = fs->data_start_lba + (cluster - 2) * fs->sectors_per_cluster;

        for (uint32_t s = 0; s < fs->sectors_per_cluster; s++) {
            uint8_t sector[ATA_SECTOR_SIZE];
            if (block_read(fs->dev, lba + s, 1, sector) != 0) return -1;

            struct fat32_dirent* e = (struct fat32_dirent*)sector;
            for (uint32_t i = 0; i < ATA_SECTOR_SIZE / 32; i++, e++) {
                if (e->name[0] == DIRENT_END)     return 0;     // no more entries
                if (e->name[0] == DIRENT_DELETED) continue;
                if (e->attr == FAT_ATTR_LFN)      continue;
                if (e->attr & FAT_ATTR_VOLUME_ID) continue;
                if (seen++ != index)              continue;     // not this one yet

                fat32_format_name(e->name, out->name);
                out->is_dir = (e->attr & FAT_ATTR_DIRECTORY) ? 1 : 0;
                out->size   = out->is_dir ? 0 : e->size;
                return 1;
            }
        }

        cluster = fat32_next_cluster(fs, cluster);
        if (++guard > 64) return -1;          // a broken (looping) cluster chain
    }
    return 0;
}

int fat32_has_label(struct block_device* dev, const char* label) {
    uint8_t sector[ATA_SECTOR_SIZE];
    if (block_read(dev, 0, 1, sector) != 0) return 0;
    if (sector[510] != 0x55 || sector[511] != 0xAA) return 0;

    const struct fat32_bpb* bpb = (const struct fat32_bpb*)sector;
    if (bpb->root_entry_count != 0 || bpb->fat_size_16 != 0) return 0;   // not FAT32
    if (bpb->boot_signature != 0x29) return 0;     // no extended BPB = no label field

    int i = 0;                                     // label is space-padded to 11
    for (; label[i] && i < 11; i++)
        if (bpb->volume_label[i] != (uint8_t)label[i]) return 0;
    for (; i < 11; i++)
        if (bpb->volume_label[i] != ' ') return 0;
    return 1;
}

int fat32_init(struct fat32_fs* fs, struct block_device* dev) {
    uint8_t sector[ATA_SECTOR_SIZE];
    fs->dev = dev;

    // Boot sector / BPB lives at LBA 0.
    if (block_read(fs->dev, 0, 1, sector) != 0) {
        kprintf("fat32: failed to read boot sector\n");
        return -1;
    }

    // The last two bytes of the boot sector must be the 0x55 0xAA signature.
    if (sector[510] != 0x55 || sector[511] != 0xAA) {
        kprintf("fat32: bad boot signature (%x %x), not a formatted volume\n",
                sector[510], sector[511]);
        return -1;
    }

    const struct fat32_bpb* bpb = (const struct fat32_bpb*)sector;

    // A couple of sanity checks that distinguish FAT32 from FAT12/16:
    // on FAT32, the 16-bit root-entry-count and 16-bit fat-size are zero.
    if (bpb->root_entry_count != 0 || bpb->fat_size_16 != 0) {
        kprintf("fat32: volume looks like FAT12/16, not FAT32\n");
        return -1;
    }
    if (bpb->bytes_per_sector != ATA_SECTOR_SIZE) {
        kprintf("fat32: unexpected sector size %d (driver assumes %d)\n",
                bpb->bytes_per_sector, ATA_SECTOR_SIZE);
        return -1;
    }

    fs->bytes_per_sector    = bpb->bytes_per_sector;
    fs->sectors_per_cluster = bpb->sectors_per_cluster;
    fs->root_cluster        = bpb->root_cluster;
    fs->fat_start_lba       = bpb->reserved_sectors;
    fs->data_start_lba      = bpb->reserved_sectors
                            + (uint32_t)bpb->num_fats * bpb->fat_size_32;

    kprintf("fat32: OK. bytes/sec=%d sec/clus=%d fats=%d fatsize=%d\n",
            (int)bpb->bytes_per_sector, (int)bpb->sectors_per_cluster,
            (int)bpb->num_fats, (int)bpb->fat_size_32);
    kprintf("fat32: fat_start=LBA %d  data_start=LBA %d  root_cluster=%d\n",
            (int)fs->fat_start_lba, (int)fs->data_start_lba, (int)fs->root_cluster);
    return 0;
}

uint32_t fat32_next_cluster(const struct fat32_fs* fs, uint32_t cluster) {
    // Each FAT32 entry is 4 bytes; cluster N's entry is at byte offset N*4.
    uint32_t fat_offset = cluster * 4;
    uint32_t fat_sector = fs->fat_start_lba + (fat_offset / ATA_SECTOR_SIZE);
    uint32_t offset_in_sector = fat_offset % ATA_SECTOR_SIZE;

    uint8_t sector[ATA_SECTOR_SIZE];
    if (block_read(fs->dev, fat_sector, 1, sector) != 0) {
        kprintf("fat32: FAT read failed at LBA %d\n", (int)fat_sector);
        return 0;
    }

    // Little-endian 32-bit entry; only the low 28 bits are the cluster number.
    uint32_t entry = (uint32_t)sector[offset_in_sector]
                   | ((uint32_t)sector[offset_in_sector + 1] << 8)
                   | ((uint32_t)sector[offset_in_sector + 2] << 16)
                   | ((uint32_t)sector[offset_in_sector + 3] << 24);
    return entry & 0x0FFFFFFF;
}

// Minimal string compare (kernel has no libc). Returns 1 if equal.
static int fat_streq(const char* a, const char* b) {
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;   // both must end together
}

int fat32_find(const struct fat32_fs* fs, const char* name, struct fat32_file* out) {
    uint32_t cluster = fs->root_cluster;
    int guard = 0;

    while (cluster >= 2 && cluster < FAT32_EOC) {
        uint32_t lba = fs->data_start_lba + (cluster - 2) * fs->sectors_per_cluster;

        for (uint32_t s = 0; s < fs->sectors_per_cluster; s++) {
            uint8_t sector[ATA_SECTOR_SIZE];
            if (block_read(fs->dev, lba + s, 1, sector) != 0) {
                kprintf("fat32: dir read failed at LBA %d\n", (int)(lba + s));
                return -1;
            }

            struct fat32_dirent* e = (struct fat32_dirent*)sector;
            for (uint32_t i = 0; i < ATA_SECTOR_SIZE / 32; i++, e++) {
                if (e->name[0] == DIRENT_END)     return -1;   // whole dir scanned
                if (e->name[0] == DIRENT_DELETED) continue;
                if (e->attr == FAT_ATTR_LFN)      continue;
                if (e->attr & FAT_ATTR_VOLUME_ID) continue;

                char pretty[13];
                fat32_format_name(e->name, pretty);
                if (fat_streq(pretty, name)) {
                    out->start_cluster = ((uint32_t)e->cluster_hi << 16) | e->cluster_lo;
                    out->size          = e->size;
                    return 0;                                  // found it
                }
            }
        }

        cluster = fat32_next_cluster(fs, cluster);
        if (++guard > 64) return -1;
    }
    return -1;   // not found
}

int fat32_read_file(const struct fat32_fs* fs, const struct fat32_file* file,
                    uint8_t* buf, uint32_t buf_size) {
    if (buf_size < file->size) {
        kprintf("fat32: buffer too small (%d < %d)\n", (int)buf_size, (int)file->size);
        return -1;
    }

    uint32_t cluster = file->start_cluster;
    uint32_t copied = 0;
    int guard = 0;

    while (cluster >= 2 && cluster < FAT32_EOC && copied < file->size) {
        uint32_t lba = fs->data_start_lba + (cluster - 2) * fs->sectors_per_cluster;

        // Read the whole cluster, sector by sector, into buf (bounded by size).
        for (uint32_t s = 0; s < fs->sectors_per_cluster && copied < file->size; s++) {
            uint8_t sector[ATA_SECTOR_SIZE];
            if (block_read(fs->dev, lba + s, 1, sector) != 0) {
                kprintf("fat32: file read failed at LBA %d\n", (int)(lba + s));
                return -1;
            }

            // Copy only up to what's left of the real file (last sector is partial).
            uint32_t remaining = file->size - copied;
            uint32_t take = (remaining < ATA_SECTOR_SIZE) ? remaining : ATA_SECTOR_SIZE;
            for (uint32_t b = 0; b < take; b++) buf[copied + b] = sector[b];
            copied += take;
        }

        cluster = fat32_next_cluster(fs, cluster);
        if (++guard > 1024) { kprintf("fat32: file chain guard hit\n"); return -1; }
    }

    if (copied != file->size) {
        kprintf("fat32: short read (%d of %d bytes)\n", (int)copied, (int)file->size);
        return -1;
    }
    return (int)copied;
}

// Read up to `n` bytes of the file starting at byte `offset` into buf.
// Returns bytes read (0 at or past end of file), or -1 on a disk error.
// Unlike fat32_read_file this works in pieces, which is what read(fd) needs.
int fat32_read_at(const struct fat32_fs* fs, const struct fat32_file* file,
                  uint32_t offset, uint8_t* buf, uint32_t n) {
    if (offset >= file->size) return 0;
    if (n > file->size - offset) n = file->size - offset;

    uint32_t cluster_bytes = fs->sectors_per_cluster * ATA_SECTOR_SIZE;
    uint32_t cluster = file->start_cluster;

    // Walk the chain to the cluster that holds `offset`.
    for (uint32_t skip = offset / cluster_bytes; skip > 0; skip--) {
        cluster = fat32_next_cluster(fs, cluster);
        if (cluster < 2 || cluster >= FAT32_EOC) return -1;   // chain shorter than size
    }

    uint32_t done = 0;
    uint32_t pos  = offset % cluster_bytes;                    // position inside the cluster
    uint8_t sector[ATA_SECTOR_SIZE];

    while (done < n) {
        if (cluster < 2 || cluster >= FAT32_EOC) return -1;
        uint32_t lba = fs->data_start_lba + (cluster - 2) * fs->sectors_per_cluster
                     + pos / ATA_SECTOR_SIZE;
        if (block_read(fs->dev, lba, 1, sector) != 0) return -1;

        uint32_t in_sector = pos % ATA_SECTOR_SIZE;
        uint32_t take = ATA_SECTOR_SIZE - in_sector;
        if (take > n - done) take = n - done;
        for (uint32_t b = 0; b < take; b++) buf[done + b] = sector[in_sector + b];
        done += take;
        pos  += take;

        if (pos == cluster_bytes) {                             // move to the next cluster
            pos = 0;
            if (done < n) cluster = fat32_next_cluster(fs, cluster);
        }
    }
    return (int)done;
}