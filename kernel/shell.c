#include "shell.h"
#include "kprintf.h"
#include "drivers/keyboard.h"
#include "fs/vfs.h"
#include "fs/fat32.h"
#include "mm/heap.h"
#include "sched/sched.h"
#include "user/elf.h"
#include "drivers/vga.h"
#include "mm/pmm.h"
#include "gui/desktop.h"
#include "drivers/mouse.h"
#include "arch/x86_64/idt.h"

// These live in main.c; declare them so the shell can launch a process.
extern struct fat32_fs g_fs;                       // the mounted filesystem (see main.c note)
struct task* spawn_user_process(const uint8_t* image, uint64_t size, int argc, char* const argv[]);

// --- tiny string helpers (no libc) ---
static int str_eq(const char* a, const char* b) {
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}
// Split "cmd arg" -> cmd in `line` (nul-terminated at the space), returns arg
// pointer (or empty string if no arg). Modifies `line` in place.
static char* split_arg(char* line) {
    char* p = line;
    while (*p && *p != ' ') p++;
    if (*p == ' ') { *p = '\0'; p++; while (*p == ' ') p++; return p; }
    return p;   // points at the trailing '\0' => empty arg
}

static void print_hex(uint64_t v, int digits) {
    static const char hex[] = "0123456789abcdef";
    for (int i = digits-1; i>=0; i--)
        kprintf("%c", hex[(v >> (i * 4)) & 0xF]);
}

static void cmd_help(void) {
    kprintf("commands:\n");
    kprintf("  ls              list files in the root directory\n");
    kprintf("  cat <file>      print a text file's contents\n");
    kprintf("  hexdump <file>  show a file's bytes (first 256)\n");
    kprintf("  run <file>      run programs (up to 4 at the same time)\n");
    kprintf("  echo <text>     print text\n");
    kprintf("  meminfo         physical memory and heap usage\n");
    kprintf("  clear           clear the screen\n");
    kprintf("  dmesg           show the kernel log (boot messages)\n");
    kprintf("  mouse           show mouse position, buttons and packet count\n");
    kprintf("  rsh             start the user shell (SHELL.ELF) again\n");
    kprintf("  blktest         test writing to the disk (uses one spare sector)\n");
    kprintf("  help            show this message\n");
}

static void cmd_clear(void) {
    vga_clear();          // screen only; the serial log keeps its history
}

// Print the kernel log a screenful at a time. The VGA console is 80x25 and
// can't scroll back, so pause before the page would push lines off the top.
#define DMESG_ROWS 22
static void cmd_dmesg(void) {
    char* buf = (char*)kmalloc(KLOG_SIZE);
    if (!buf) { kprintf("dmesg: out of memory\n"); return; }

    uint32_t n = klog_snapshot(buf, KLOG_SIZE);
    if (klog_wrapped()) {
        static const char note[] = "(older messages were overwritten)\n";
        console_write(note, sizeof(note) - 1);
    }

    uint32_t i = 0, rows = 0;
    char answer[16];
    while (i < n) {
        uint32_t start = i;
        while (i < n && buf[i] != '\n') i++;
        if (i < n) i++;                              // include the newline
        uint32_t len = i - start;
        console_write(buf + start, len);

        // a long line wraps onto several 80-column rows
        uint32_t text = (len > 0 && buf[i - 1] == '\n') ? len - 1 : len;
        rows += (text == 0) ? 1 : (text + 79) / 80;

        if (rows >= DMESG_ROWS && i < n) {
            static const char more[] = "-- more: Enter = next page, q + Enter = quit --";
            console_write(more, sizeof(more) - 1);
            while (!keyboard_poll_line(answer, sizeof(answer)))
                __asm__ volatile ("hlt");
            if (answer[0] == 'q') break;
            rows = 0;
        }
    }
    if (n > 0 && buf[n - 1] != '\n' && i >= n) console_write("\n", 1);
    kfree(buf);
}

static void cmd_mouse(void) {
    struct mouse_state m;
    mouse_get(&m);
    kprintf("mouse: x=%d y=%d buttons=%s%s%s packets=%d\n", m.x, m.y,
            (m.buttons & MOUSE_LEFT)   ? "L" : "-",
            (m.buttons & MOUSE_MIDDLE) ? "M" : "-",
            (m.buttons & MOUSE_RIGHT)  ? "R" : "-",
            (int)m.packets);
}

static void cmd_echo(const char* text) {
    kprintf("%s\n", text);
}

static void cmd_meminfo(void) {
    uint64_t total = pmm_total_frames();
    uint64_t used  = pmm_used_frames();
    kprintf("physical memory (4 KB frames):\n");
    kprintf("  total          %d frames  (%d KB)\n", (int)total, (int)(total * 4));
    kprintf("  used/reserved  %d frames  (%d KB)\n", (int)used, (int)(used * 4));
    kprintf("  free           %d frames  (%d KB)\n", (int)(total - used), (int)((total - used) * 4));

    struct heap_stats h;
    heap_get_stats(&h);
    kprintf("kernel heap:\n");
    kprintf("  capacity       %d KB\n", (int)(h.capacity / 1024));
    kprintf("  used           %d bytes\n", (int)h.used);
    kprintf("  free           %d bytes  (largest block %d bytes)\n",
            (int)h.free, (int)h.largest_free);
    kprintf("  blocks         %d  (header overhead %d bytes)\n",
            (int)h.blocks, (int)(h.capacity - h.used - h.free));
}

#define HEXDUMP_MAX 256

static void cmd_hexdump(const char* name) {
    if (name[0] == '\0') { kprintf("usage: hexdump <file>\n"); return; }

    struct vfs_file f;
    if (vfs_open(name, &f) != 0) { kprintf("hexdump: '%s' not found\n", name); return; }
    uint8_t* buf = (uint8_t*)kmalloc(f.size ? f.size : 1);
    if (!buf) { kprintf("hexdump: out of memory\n"); return; }
    if (vfs_read(&f, buf, f.size) != (int)f.size) {
        kprintf("hexdump: read error\n"); kfree(buf); return;
    }

    uint32_t n = (f.size < HEXDUMP_MAX) ? f.size : HEXDUMP_MAX;
    for (uint32_t off = 0; off < n; off += 16) {
        print_hex(off, 8);
        kprintf("  ");
        for (uint32_t i = 0; i < 16; i++) {
            if (off + i < n) { print_hex(buf[off + i], 2); kprintf(" "); }
            else             { kprintf("   "); }
            if (i == 7) kprintf(" ");                  // gap between the two 8-byte halves
        }
        kprintf(" |");
        for (uint32_t i = 0; i < 16 && off + i < n; i++) {
            uint8_t c = buf[off + i];
            kprintf("%c", (c >= 32 && c < 127) ? c : '.');   // non-printables as '.'
        }
        kprintf("|\n");
    }
    if (f.size > n)
        kprintf("(showing first %d of %d bytes)\n", (int)n, (int)f.size);
    kfree(buf);
}

static void cmd_ls(void) {
    if (!vfs_is_mounted()) { kprintf("ls: no filesystem mounted\n"); return; }
    fat32_list_root(&g_fs);
}

static void cmd_cat(const char* name) {
    struct vfs_file f;
    if (vfs_open(name, &f) != 0) { kprintf("cat: '%s' not found\n", name); return; }
    uint8_t* buf = (uint8_t*)kmalloc(f.size + 1);
    if (!buf) { kprintf("cat: out of memory\n"); return; }
    if (vfs_read(&f, buf, f.size) != (int)f.size) { kprintf("cat: read error\n"); kfree(buf); return; }
    buf[f.size] = '\0';
    // print as text; kprintf %s stops at nul, which is fine for text files
    kprintf("%s\n", (char*)buf);
    kfree(buf);
}

// blktest: try block_write() on the root device. It uses the last reserved
// sector of the FAT32 volume, which nothing else uses, and leaves a run
// counter there: on a disk whose writes persist (the ATA disk in QEMU) the
// count survives a reboot; on the RAM disk it's back to 0 after a reboot.
#define BLKTEST_MAGIC "RVXBLKT"             // 7 chars + NUL = 8 bytes

static int same_sector(const uint8_t* a, const uint8_t* b) {
    for (int i = 0; i < BLOCK_SECTOR_SIZE; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static void cmd_blktest(void) {
    static uint8_t buf[BLOCK_SECTOR_SIZE], back[BLOCK_SECTOR_SIZE];  // off the stack
    struct block_device* dev = g_fs.dev;
    if (!vfs_is_mounted() || !dev) { kprintf("blktest: no filesystem mounted\n"); return; }
    if (g_fs.fat_start_lba < 16) { kprintf("blktest: no spare reserved sector\n"); return; }
    uint32_t s = g_fs.fat_start_lba - 1;    // last reserved sector, before the FAT

    kprintf("blktest: device %s (%s), scratch sector %d\n",
            dev->name, dev->write ? "has a write op" : "read-only", (int)s);
    if (block_read(dev, s, 1, buf) != 0) { kprintf("blktest: read FAILED\n"); return; }

    uint32_t runs = 0;
    const char* magic = BLKTEST_MAGIC;
    int has_magic = 1;
    for (int i = 0; i < 8; i++) if (buf[i] != (uint8_t)magic[i]) has_magic = 0;
    if (has_magic) runs = *(uint32_t*)(buf + 8);
    kprintf("blktest: this test ran %d time(s) before on this disk\n", (int)runs);

    // 1. a pattern goes out and comes back unchanged
    for (int i = 0; i < BLOCK_SECTOR_SIZE; i++) buf[i] = (uint8_t)(i ^ 0xA5);
    int ok = block_write(dev, s, 1, buf) == 0 && block_read(dev, s, 1, back) == 0
             && same_sector(buf, back);
    kprintf("blktest: write + read back a pattern ...... %s\n", ok ? "ok" : "FAILED");

    // 2. leave the counter for next time
    for (int i = 0; i < BLOCK_SECTOR_SIZE; i++) buf[i] = 0;
    for (int i = 0; i < 8; i++) buf[i] = (uint8_t)magic[i];
    *(uint32_t*)(buf + 8) = runs + 1;
    ok = block_write(dev, s, 1, buf) == 0 && block_read(dev, s, 1, back) == 0
         && same_sector(buf, back);
    kprintf("blktest: store run counter %d .............. %s\n", (int)(runs + 1), ok ? "ok" : "FAILED");

    // 3. writes outside the device are refused before reaching the driver
    ok = block_write(dev, dev->sectors, 1, buf) != 0 &&
         block_write(dev, dev->sectors - 1, 2, buf) != 0 &&
         block_write(dev, s, 0, buf) != 0;
    kprintf("blktest: out-of-range writes refused ...... %s\n", ok ? "ok" : "FAILED");
}

// Load one program and start it. Returns its task, or NULL on failure.
static struct task* start_program(const char* name) {
    struct vfs_file f;
    if (vfs_open(name, &f) != 0) { kprintf("run: '%s' not found\n", name); return NULL; }
    uint8_t* image = (uint8_t*)kmalloc(f.size);
    if (!image) { kprintf("run: out of memory\n"); return NULL; }
    if (vfs_read(&f, image, f.size) != (int)f.size) {
        kprintf("run: read error\n"); kfree(image); return NULL;
    }
    char* argv[1] = { (char*)name };
    struct task* proc = spawn_user_process(image, f.size, 1, argv);
    kfree(image);
    if (!proc) { kprintf("run: failed to start '%s'\n", name); return NULL; }
    kprintf("run: started '%s' (task %d)\n", name, proc->id);
    return proc;
}

// run A [B ...]: start up to RUN_MAX programs at once, wait for all of them,
// then reap each one. Running two at a time is what exposes bugs in
// per-task state (registers, FPU/SSE, address spaces).
#define RUN_MAX 4
static void cmd_run(char* args) {
    char*        names[RUN_MAX];
    struct task* procs[RUN_MAX];
    int n = 0, given = 0;

    char* p = args;
    while (*p && n < RUN_MAX) {             // split the arguments on spaces
        while (*p == ' ') p++;
        if (!*p) break;
        names[n] = p;
        given++;
        while (*p && *p != ' ') p++;
        if (*p) *p++ = '\0';
        procs[n] = start_program(names[n]);
        if (procs[n]) n++;
    }

    if (given == 0) { kprintf("usage: run <file> [file ...] (up to %d at once)\n", RUN_MAX); return; }
    if (n == 0) return;

    // Wait for each one in turn. task_wait takes the shell off the CPU until
    // that program exits (no busy loop), then reaps it.
    for (int i = 0; i < n; i++) {
        int code, killed;
        task_wait(procs[i]->id, &code, &killed);
        if (killed >= 0)
            kprintf("run: '%s' killed (%s)\n", names[i], exception_name(killed));
        else
            kprintf("run: '%s' exited with code %d\n", names[i], code);
    }
}

// Start the user shell and be its parent until it exits. Meanwhile the boot
// task does what init does on Unix: it adopts orphans (programs whose parent
// exited without waiting) and reaps each one the moment it finishes.
static void run_user_shell(void) {
    struct task* sh = start_program("SHELL.ELF");
    if (!sh) {
        kprintf("init: no user shell, staying in the kernel shell\n");
        return;
    }
    int sh_id = sh->id;
    for (;;) {
        int code, killed;
        int id = task_wait(-1, &code, &killed);    // any child: rsh or an orphan
        if (id < 0) return;                         // no children at all
        if (id != sh_id) {
            kprintf("[orphan task %d exited with code %d]\n", id, code);
            continue;
        }
        if (killed >= 0)
            kprintf("init: rsh crashed (%s)\n", exception_name(killed));
        else
            kprintf("init: rsh exited with code %d\n", code);
        return;
    }
}

void shell_run(void) {
    char line[128];
    task_create(desktop_task);          // clock + mouse, in their own task
    run_user_shell();                   // returns when rsh exits or crashes

    kprintf("\nRevinixOS kernel debug shell. Type 'help', or 'rsh' for the user shell.\n");
    kprintf("$ ");

    for (;;) {
        if (keyboard_poll_line(line, sizeof(line))) {
            // kprintf("[dbg] raw line: '%s'\n", line);
            char* arg = split_arg(line);      // line now holds just the command word

            if (line[0] == '\0')          { /* empty line */ }
            else if (str_eq(line, "help")) cmd_help();
            else if (str_eq(line, "ls"))   cmd_ls();
            else if (str_eq(line, "cat"))  cmd_cat(arg);
            else if (str_eq(line, "run"))  cmd_run(arg);
            else if (str_eq(line, "clear")) cmd_clear();
            else if (str_eq(line, "echo")) cmd_echo(arg);
            else if (str_eq(line, "meminfo")) cmd_meminfo();
            else if (str_eq(line, "hexdump")) cmd_hexdump(arg);
            else if (str_eq(line, "dmesg")) cmd_dmesg();
            else if (str_eq(line, "mouse")) cmd_mouse();
            else if (str_eq(line, "rsh")) run_user_shell();
            else if (str_eq(line, "blktest")) cmd_blktest();
            else kprintf("unknown command: '%s' (try 'help')\n", line);

            kprintf("$ ");
        }
        __asm__ volatile ("hlt");
        sched_reap_orphans();       //programs whose parent exited without waiting
    }
}