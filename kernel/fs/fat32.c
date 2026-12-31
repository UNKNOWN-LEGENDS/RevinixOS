#include "fat32.h"
#include "../drivers/ata.h"
#include "../kprintf.h"
#include "../drivers/rtc.h"
#include "../../userland/libc/include/errno.h"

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
    fs->num_fats            = bpb->num_fats;
    fs->fat_size            = bpb->fat_size_32;
    fs->total_clusters      = (bpb->total_sectors_32 - fs->data_start_lba)
                            / bpb->sectors_per_cluster;
    fs->fsinfo_lba          = (bpb->fs_info != 0 && bpb->fs_info != 0xFFFF) ? bpb->fs_info : 0;
    fs->next_free           = 2;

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
                    out->dir_lba = lba + s;
                    out->dir_off  =  i * 32;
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

// ======================= writing =======================
//
// Order of updates, so that a crash part-way never damages data a file
// already had: 1) allocate + link clusters, 2) write the data, 3) update
// the directory entry (size) last. The worst a crash can leave is clusters
// that are allocated but not counted in any size ("lost clusters", which
// fsck reclaims).

static uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

// Set cluster's FAT entry to `value` in EVERY copy of the FAT: tools like
// fsck compare the copies. The top 4 bits of an entry are reserved: keep them.
static int fat32_set_entry(struct fat32_fs* fs, uint32_t cluster, uint32_t value) {
    uint32_t off = cluster * 4;
    uint8_t sector[ATA_SECTOR_SIZE];
    for (uint32_t f = 0; f < fs->num_fats; f++) {
        uint32_t lba = fs->fat_start_lba + f * fs->fat_size + off / ATA_SECTOR_SIZE;
        if (block_read(fs->dev, lba, 1, sector) != 0) return -1;
        uint8_t* e = sector + off % ATA_SECTOR_SIZE;
        wr32(e, (rd32(e) & 0xF0000000) | (value & 0x0FFFFFFF));
        if (block_write(fs->dev, lba, 1, sector) != 0) return -1;
    }
    return 0;
}

// Keep the FSInfo sector's free-cluster count right (fsck checks it).
// 0xFFFFFFFF there means "unknown" and is left alone.
static void fat32_fsinfo_adjust(struct fat32_fs* fs, int delta) {
    if (!fs->fsinfo_lba) return;
    uint8_t sector[ATA_SECTOR_SIZE];
    if (block_read(fs->dev, fs->fsinfo_lba, 1, sector) != 0) return;
    if (rd32(sector) != 0x41615252 || rd32(sector + 484) != 0x61417272) return;  // not FSInfo
    uint32_t free = rd32(sector + 488);
    if (free != 0xFFFFFFFF) wr32(sector + 488, free + (uint32_t)delta);
    wr32(sector + 492, fs->next_free);              // hint: where free space starts
    block_write(fs->dev, fs->fsinfo_lba, 1, sector);
}

// Find a free cluster (FAT entry 0), mark it end-of-chain and fill it with
// zeros, so no old data from a deleted file can show up in this one.
// Returns its number, or 0 if the disk is full / on an I/O error.
static uint32_t fat32_alloc_cluster(struct fat32_fs* fs) {
    uint32_t first = 2, last = fs->total_clusters + 1;
    uint32_t c = (fs->next_free >= first && fs->next_free <= last) ? fs->next_free : first;
    uint8_t sector[ATA_SECTOR_SIZE];
    uint32_t loaded = 0xFFFFFFFF;                   // which FAT sector is in `sector`

    for (uint32_t tries = 0; tries < fs->total_clusters; tries++, c++) {
        if (c > last) c = first;                    // wrap around
        uint32_t lba = fs->fat_start_lba + (c * 4) / ATA_SECTOR_SIZE;
        if (lba != loaded) {
            if (block_read(fs->dev, lba, 1, sector) != 0) return 0;
            loaded = lba;
        }
        if ((rd32(sector + (c * 4) % ATA_SECTOR_SIZE) & 0x0FFFFFFF) != 0) continue;

        if (fat32_set_entry(fs, c, 0x0FFFFFFF) != 0) return 0;      // end of chain
        uint8_t zero[ATA_SECTOR_SIZE];
        for (int i = 0; i < ATA_SECTOR_SIZE; i++) zero[i] = 0;
        uint32_t data = fs->data_start_lba + (c - 2) * fs->sectors_per_cluster;
        for (uint32_t s = 0; s < fs->sectors_per_cluster; s++)
            if (block_write(fs->dev, data + s, 1, zero) != 0) return 0;

        fs->next_free = c + 1;
        fat32_fsinfo_adjust(fs, -1);
        return c;
    }
    return 0;                                       // every cluster is in use
}

// Write the file's size, start cluster and modification time into its
// directory entry. FAT stores time as packed fields, 2-second resolution.
static int fat32_update_dirent(struct fat32_fs* fs, const struct fat32_file* file) {
    uint8_t sector[ATA_SECTOR_SIZE];
    if (!file->dir_lba) return 0;           // deleted while open: it has no entry now
    if (block_read(fs->dev, file->dir_lba, 1, sector) != 0) return -1;
    struct fat32_dirent* e = (struct fat32_dirent*)(sector + file->dir_off);
    e->size       = file->size;
    e->cluster_hi = (uint16_t)(file->start_cluster >> 16);
    e->cluster_lo = (uint16_t)(file->start_cluster & 0xFFFF);

    struct rtc_time t;
    rtc_read(&t);
    e->write_date  = (uint16_t)(((t.year - 1980) << 9) | (t.month << 5) | t.day);
    e->write_time  = (uint16_t)((t.hour << 11) | (t.minute << 5) | (t.second / 2));
    e->access_date = e->write_date;
    return block_write(fs->dev, file->dir_lba, 1, sector);
}

int fat32_write_at(struct fat32_fs* fs, struct fat32_file* file,
                   uint32_t offset, const uint8_t* buf, uint32_t n) {
    if (offset > file->size) return -EINVAL;            // would leave a hole
    if (n == 0) return 0;
    uint64_t end = (uint64_t)offset + n;
    if (end > 0xFFFFFFFFull) return -EFBIG;              // FAT32 files stop at 4 GB - 1

    uint32_t cluster_bytes = fs->sectors_per_cluster * ATA_SECTOR_SIZE;
    uint32_t need = (uint32_t)((end + cluster_bytes - 1) / cluster_bytes);

    // 1. Make the cluster chain long enough for `end` bytes.
    if (file->start_cluster == 0) {                      // empty file: no chain yet
        uint32_t c = fat32_alloc_cluster(fs);
        if (!c) return -ENOSPC;
        file->start_cluster = c;
        if (fat32_update_dirent(fs, file) != 0) return -EIO;   // so the cluster isn't lost
    }
    uint32_t cluster = file->start_cluster;
    for (uint32_t have = 1; have < need; have++) {
        uint32_t next = fat32_next_cluster(fs, cluster);
        if (next < 2 || next >= FAT32_EOC) {             // chain ends here: extend it
            next = fat32_alloc_cluster(fs);
            if (!next) return -ENOSPC;
            if (fat32_set_entry(fs, cluster, next) != 0) return -EIO;
        }
        cluster = next;
    }

    // 2. Copy the data in, sector by sector. A partly-covered sector is
    //    read first so the bytes around the new ones are kept.
    cluster = file->start_cluster;
    for (uint32_t skip = offset / cluster_bytes; skip > 0; skip--)
        cluster = fat32_next_cluster(fs, cluster);

    uint32_t done = 0;
    uint32_t pos  = offset % cluster_bytes;              // position inside the cluster
    uint8_t sector[ATA_SECTOR_SIZE];
    while (done < n) {
        if (cluster < 2 || cluster >= FAT32_EOC) return -EIO;
        uint32_t lba = fs->data_start_lba + (cluster - 2) * fs->sectors_per_cluster
                     + pos / ATA_SECTOR_SIZE;
        uint32_t in_sector = pos % ATA_SECTOR_SIZE;
        uint32_t take = ATA_SECTOR_SIZE - in_sector;
        if (take > n - done) take = n - done;

        if (take < ATA_SECTOR_SIZE && block_read(fs->dev, lba, 1, sector) != 0) return -EIO;
        for (uint32_t b = 0; b < take; b++) sector[in_sector + b] = buf[done + b];
        if (block_write(fs->dev, lba, 1, sector) != 0) return -EIO;

        done += take;
        pos  += take;
        if (pos == cluster_bytes) {
            pos = 0;
            if (done < n) cluster = fat32_next_cluster(fs, cluster);
        }
    }

    // 3. Only now record the new size (and the time) in the directory.
    if (end > file->size) file->size = (uint32_t)end;
    if (fat32_update_dirent(fs, file) != 0) return -EIO;
    return (int)n;
}

// ======================= creating and truncating =======================

// "notes.txt" -> "NOTES   TXT" (the 11 bytes a directory entry stores).
// Short names only: 1-8 characters, optionally a dot and 1-3 more, from the
// set FAT allows. Lowercase is uppercased. Returns 0 or -EINVAL / -ENAMETOOLONG.
static int fat32_make_83(const char* name, uint8_t out[11]) {
    static const char extra[] = "!#$%&'()-@^_`{}~";    // allowed besides A-Z 0-9
    for (int i = 0; i < 11; i++) out[i] = ' ';

    int part = 0, len = 0;                               // part 0 = base, 1 = extension
    for (const char* p = name; *p; p++) {
        char c = *p;
        if (c == '.') {
            if (part == 1 || len == 0) return -EINVAL;   // two dots, or ".TXT"
            part = 1; len = 0;
            continue;
        }
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        int ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        for (const char* x = extra; !ok && *x; x++) if (c == *x) ok = 1;
        if (!ok) return -EINVAL;                         // space, '/', '*', ...
        if (len == (part == 0 ? 8 : 3)) return -ENAMETOOLONG;
        out[(part == 0 ? 0 : 8) + len++] = (uint8_t)c;
    }
    if (out[0] == ' ' || (part == 1 && len == 0)) return -EINVAL;   // "" or "NAME."
    return 0;
}

static void fat32_stamp(uint16_t* date, uint16_t* time) {
    struct rtc_time t;
    rtc_read(&t);
    *date = (uint16_t)(((t.year - 1980) << 9) | (t.month << 5) | t.day);
    *time = (uint16_t)((t.hour << 11) | (t.minute << 5) | (t.second / 2));
}

int fat32_create(struct fat32_fs* fs, const char* name, struct fat32_file* out) {
    uint8_t raw[11];
    int err = fat32_make_83(name, raw);
    if (err) return err;
    if (fat32_find(fs, name, out) == 0) return -EEXIST;

    // Find a free slot in the root directory: a deleted entry, or the end
    // marker (everything after it is free too). No slot: grow the directory.
    uint32_t cluster = fs->root_cluster, last = cluster;
    uint32_t slot_lba = 0, slot_off = 0;
    uint8_t sector[ATA_SECTOR_SIZE];
    int guard = 0;
    while (!slot_lba && cluster >= 2 && cluster < FAT32_EOC) {
        uint32_t lba = fs->data_start_lba + (cluster - 2) * fs->sectors_per_cluster;
        for (uint32_t s = 0; s < fs->sectors_per_cluster && !slot_lba; s++) {
            if (block_read(fs->dev, lba + s, 1, sector) != 0) return -EIO;
            for (uint32_t i = 0; i < ATA_SECTOR_SIZE / 32; i++) {
                uint8_t first = sector[i * 32];
                if (first == DIRENT_END || first == DIRENT_DELETED) {
                    slot_lba = lba + s;
                    slot_off = i * 32;
                    break;
                }
            }
        }
        last = cluster;
        cluster = fat32_next_cluster(fs, cluster);
        if (++guard >= 64) return -ENOSPC;               // readers stop at 64 clusters
    }
    if (!slot_lba) {                                     // every slot used: add a cluster
        uint32_t c = fat32_alloc_cluster(fs);            // (zeroed = all end markers)
        if (!c) return -ENOSPC;
        if (fat32_set_entry(fs, last, c) != 0) return -EIO;
        slot_lba = fs->data_start_lba + (c - 2) * fs->sectors_per_cluster;
        slot_off = 0;
    }

    // Fill in the entry: an empty file has no clusters (start cluster 0).
    if (block_read(fs->dev, slot_lba, 1, sector) != 0) return -EIO;
    struct fat32_dirent* e = (struct fat32_dirent*)(sector + slot_off);
    uint8_t* b = (uint8_t*)e;
    for (int i = 0; i < 32; i++) b[i] = 0;
    for (int i = 0; i < 11; i++) e->name[i] = raw[i];
    e->attr = 0x20;                                      // ARCHIVE: a normal file
    uint16_t date, time;
    fat32_stamp(&date, &time);
    e->create_date = e->write_date = e->access_date = date;
    e->create_time = e->write_time = time;
    if (block_write(fs->dev, slot_lba, 1, sector) != 0) return -EIO;

    out->start_cluster = 0;
    out->size          = 0;
    out->dir_lba       = slot_lba;
    out->dir_off       = slot_off;
    return 0;
}

int fat32_free_chain(struct fat32_fs* fs, uint32_t cluster) {
    int freed = 0;
    for (uint32_t n = 0; cluster >= 2 && cluster < FAT32_EOC && n < fs->total_clusters; n++) {
        uint32_t next = fat32_next_cluster(fs, cluster);
        if (fat32_set_entry(fs, cluster, 0) != 0) return -EIO;   // 0 = free
        if (cluster < fs->next_free) fs->next_free = cluster;    // reuse it soon
        freed++;
        cluster = next;
    }
    fat32_fsinfo_adjust(fs, freed);
    return 0;
}

int fat32_truncate(struct fat32_fs* fs, struct fat32_file* file) {
    uint32_t cluster = file->start_cluster;

    // Directory entry first (size 0, no clusters), THEN free the chain: a
    // crash in between leaves lost clusters, never a file pointing at
    // clusters that are free (and might go to another file).
    file->start_cluster = 0;
    file->size = 0;
    if (fat32_update_dirent(fs, file) != 0) return -EIO;
    return fat32_free_chain(fs, cluster);
}

int fat32_remove_entry(struct fat32_fs* fs, struct fat32_file* file) {
    uint8_t sector[ATA_SECTOR_SIZE];
    if (!file->dir_lba) return 0;                        // already has no name
    if (block_read(fs->dev, file->dir_lba, 1, sector) != 0) return -EIO;
    struct fat32_dirent* e = (struct fat32_dirent*)(sector + file->dir_off);
    if (e->attr & FAT_ATTR_DIRECTORY) return -EISDIR;    // directories: not this way
    e->name[0] = DIRENT_DELETED;                         // the slot is free again
    if (block_write(fs->dev, file->dir_lba, 1, sector) != 0) return -EIO;
    file->dir_lba = 0;                                   // no entry to update any more
    file->dir_off = 0;
    return 0;
}