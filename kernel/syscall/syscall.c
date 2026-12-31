#include "syscall.h"
#include "../arch/x86_64/idt.h"
#include "../kprintf.h"
#include "../drivers/serial.h"
#include <stdint.h>
#include "../mm/uaccess.h"
#include "../sched/sched.h"
#include "../fs/file.h"
#include "../mm/heap.h"
#include "../drivers/keyboard.h"
#include "../mm/pmm.h"
#include "../mm/vmm.h"
#include "../user/layout.h"
#include "../../userland/libc/include/errno.h"
#include "../arch/x86_64/timer.h"
#include "../drivers/rtc.h"
#include "../fs/vfs.h"

extern void syscall_entry(void);
void set_gate_external(int vec, void* handler, uint8_t type_attr);

#define WRITE_MAX   (1024 * 1024)      // one call may print at most 1 MB
#define WRITE_CHUNK 256

// write() to a file: copy the program's bytes in chunk by chunk and hand each 
// chunk to the filesystem at the file's offset. O_APPEND jumps to the end first.
// Returns bytes written, or -errno if nothing was written.
#define FILE_CHUNK 512

static int64_t file_write(struct file* f, uint64_t ubuf, uint64_t count) {
    if ((f->flags & O_ACCMODE) == O_RDONLY) return -EBADF;     // not open for writing
    if (count > WRITE_MAX) return -EINVAL;
    if (!user_range_ok(ubuf, count, 0)) return -EFAULT;     // check it all before writing any
    if (f->flags & O_APPEND) f->offset = vfs_size(&f->vf);  // the end as everyone sees it

    uint8_t kbuf[FILE_CHUNK];
    uint64_t done = 0;
    while (done < count) {
        uint32_t n = (count - done > FILE_CHUNK) ? FILE_CHUNK : (uint32_t)(count - done);
        if (copy_from_user(kbuf, ubuf + done, n) != 0)
            return done ? (int64_t)done : -EFAULT;
        int r = vfs_write_at(&f->vf, f->offset, kbuf, n);
        if (r < 0) return done ? (int64_t)done : (r == -1 ? -EIO : r);
        f->offset += (uint32_t)r;
        done += (uint64_t)r;
    }
    return (int64_t)done;
}

// SYS_WRITE(fd, buf, count): write `count` bytes from the user buffer to fd:
// the console, or a file opened with O_WRONLY / O_RDWR.
// Returns bytes written, -EBADF for a closed or read-only fd, -EISDIR, or
// -EFAULT if any byte of the buffer isn't valid user memory (nothing written).

static int64_t sys_write(uint64_t fd, uint64_t ubuf, uint64_t count) {
    struct file* f = fd_get(sched_current()->fds, (int64_t)fd);
    if (!f) return -EBADF;
    if (f->kind == FILE_DIR) return -EISDIR;
    if (f->kind == FILE_VFS) return file_write(f, ubuf, count);
    if (count > WRITE_MAX) return -EINVAL;
    if (!user_range_ok(ubuf, count, 0)) return -EFAULT;   // check it all before printing any

    char kbuf[WRITE_CHUNK];
    uint64_t done = 0;
    while (done < count) {
        uint64_t n = count - done;
        if (n > WRITE_CHUNK) n = WRITE_CHUNK;
        if (copy_from_user(kbuf, ubuf + done, n) != 0)
            return done ? (int64_t)done : -EFAULT;
        for (uint64_t i = 0; i < n; i++) kprintf("%c", kbuf[i]);
        done += n;
    }
    return (int64_t)done;
}

// SYS_OPEN(path, flags): open a file in the root directory for reading
// (O_RDONLY), writing (O_WRONLY) or both (O_RDWR). Extra flags: O_CREAT
// (make it if missing), O_EXCL (with O_CREAT: it must not exist yet),
// O_TRUNC (empty it first), O_APPEND, O_DIRECTORY.
// Returns the new fd, or -ENOENT / -EEXIST / -EISDIR / -ENOTDIR / -EFAULT /
// -ENAMETOOLONG / -EMFILE / -ENOSPC / -EIO / -EINVAL.
#define PATH_MAX 64

// Accept "/NAME.EXT" and lowercase: FAT short names are uppercase and
// looked up case-insensitively. Edits path in place, returns the name.
static char* fat_name(char* path) {
    char* name = path;
    if (name[0] == '/') name++;
    for (char* c = name; *c; c++)
        if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 'a' + 'A');
    return name;
}

static int64_t sys_open(uint64_t upath, uint64_t flags) {
    uint64_t mode = flags & O_ACCMODE;
    if (mode == O_ACCMODE) return -EINVAL;                          // 3 isn't a mode
    if (flags & ~(uint64_t)(O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC | O_APPEND | O_DIRECTORY))
        return -EINVAL;                                             // unknown flag
    if ((flags & O_TRUNC) && mode == O_RDONLY) return -EINVAL;      // can't empty it read-only

    char path[PATH_MAX];
    int len = strncpy_from_user(path, upath, PATH_MAX);
    if (len < 0) return len;

    char * name = fat_name(path);

    int err = 0;
    struct file* f = file_open(name, &err);
    if (!f && err == -ENOENT && (flags & O_CREAT)) {
        f = file_create(name, &err);        // didnt exist: make it
    } else if (f && (flags & O_CREAT) && (flags & O_EXCL)) {
        kfree(f);               //had to be new, but exists
        return -EEXIST;
    }
    if (!f) return err;

    if ((flags & O_DIRECTORY) && f->kind != FILE_DIR) {   // opendir() of a file
        kfree(f);
        return -ENOTDIR;
    }
    if (f->kind == FILE_DIR && (flags & O_ACCMODE) != O_RDONLY) {   // no writing to "/"
        kfree(f);
        return -EISDIR;
    }
    if ((flags & O_TRUNC) && f->kind == FILE_VFS && f->vf.size > 0 &&
        vfs_truncate(&f->vf) != 0) {
        kfree(f);
        return -EIO;
    }
    f->flags = (int)flags;

    int fd = fd_install(sched_current()->fds, f);
    if (fd < 0) kfree(f);                  // table full: don't leak the file
    return fd;
}

// ---- keyboard input (fd 0) ----
// "Line mode", like a Unix terminal: read() waits until the user presses
// Enter, then hands out the line plus '\n'. If the program asks for fewer
// bytes than the line holds, the rest is kept for its next read().
#define CONSOLE_LINE_MAX 130            // 128 chars + '\n' + NUL

static char     con_line[CONSOLE_LINE_MAX];
static uint32_t con_len = 0;            // bytes in con_line
static uint32_t con_pos = 0;            // next byte to hand out

static int64_t console_read(uint64_t ubuf, uint64_t count) {
    if (count == 0) return 0;
    if (!user_range_ok(ubuf, count, 1)) return -EFAULT;   // check BEFORE waiting

    if (con_pos == con_len) {                // nothing left over: wait for a new line
        char line[CONSOLE_LINE_MAX - 1];
        // We're inside int 0x80, so interrupts are off. Turn them on while we
        // wait, or the keyboard IRQ could never deliver the line.
        __asm__ volatile ("sti");
        while (!keyboard_poll_line(line, sizeof(line))) {
            yield();                         // let other tasks run
            __asm__ volatile ("sti; hlt");   // then sleep until the next interrupt
        }
        uint32_t n = 0;
        while (line[n] && n < sizeof(line) - 1) { con_line[n] = line[n]; n++; }
        con_line[n++] = '\n';
        con_len = n;
        con_pos = 0;
    }

    uint64_t take = con_len - con_pos;
    if (take > count) take = count;
    if (copy_to_user(ubuf, con_line + con_pos, take) != 0) return -EFAULT;
    con_pos += (uint32_t)take;
    return (int64_t)take;
}

// SYS_READ(fd, buf, count): read up to `count` bytes from fd into the user
// buffer, advancing the file position. Returns bytes read (0 = end of file),
// -EBADF or -EFAULT (buffer isn't writable user memory). fd 0 waits for a
// line from the keyboard.

#define READ_CHUNK 512

static int64_t sys_read(uint64_t fd, uint64_t ubuf, uint64_t count) {
    struct file* f = fd_get(sched_current()->fds, (int64_t)fd);
    if (!f) return -EBADF;
    if (f->kind == FILE_CONSOLE) return console_read(ubuf, count);
    if (f->kind == FILE_DIR) return -EISDIR;                // use readdir
    if ((f->flags & O_ACCMODE) == O_WRONLY) return -EBADF;  // opened write-only
    if (count > WRITE_MAX) count = WRITE_MAX;
    if (!user_range_ok(ubuf, count, 1)) return -EFAULT;     // must be WRITABLE

    uint8_t kbuf[READ_CHUNK];
    uint64_t done = 0;
    while (done < count) {
        uint32_t want = (count - done > READ_CHUNK) ? READ_CHUNK : (uint32_t)(count - done);
        int got = vfs_read_at(&f->vf, f->offset, kbuf, want);
        if (got < 0) return done ? (int64_t)done : -EINVAL;
        if (got == 0) break;                                  // end of file
        if (copy_to_user(ubuf + done, kbuf, (uint64_t)got) != 0)
            return done ? (int64_t)done : -EFAULT;
        f->offset += (uint32_t)got;
        done += (uint64_t)got;
    }
    return (int64_t)done;
}

// SYS_CLOSE(fd): returns 0 or -EBADF.
static int64_t sys_close(uint64_t fd) {
    return fd_close(sched_current()->fds, (int64_t)fd);
}

// SYS_BRK(addr): move the end of the caller's heap ("program break") to addr.
// addr = 0 just asks where it is. Growing maps fresh zeroed rw- pages,
// shrinking unmaps and frees them. Returns the new break, or the OLD break
// if the request was refused (outside the heap area, or out of memory) -
// the same convention as Linux.
static int64_t sys_brk(uint64_t addr) {
    struct task* t = sched_current();
    if (t->brk_start < USER_IMAGE_MIN) return -ENOMEM;      // no heap set up; never map the NULL area
    if (addr == 0) return (int64_t)t->brk;
    if (addr < t->brk_start || addr > t->brk_start + USER_HEAP_MAX || addr > USER_IMAGE_MAX)
        return (int64_t)t->brk;

    uint64_t old_end = (t->brk + 4095) & ~4095ull;     // first page NOT in the heap
    uint64_t new_end = (addr + 4095) & ~4095ull;

    if (new_end > old_end) {                           // grow
        for (uint64_t a = old_end; a < new_end; a += 4096) {
            uint64_t f = pmm_alloc_frame();
            if (!f) {                                  // out of memory: undo this call
                for (uint64_t u = old_end; u < a; u += 4096) {
                    uint64_t p = vmm_get_phys_in(t->pml4, u);
                    vmm_unmap_page_in(t->pml4, u);
                    pmm_free_frame(p);
                }
                return (int64_t)t->brk;
            }
            uint8_t* page = (uint8_t*)phys_to_virt(f);
            for (int i = 0; i < 4096; i++) page[i] = 0;
            vmm_map_page_in(t->pml4, a, f, PAGE_WRITABLE | PAGE_USER | vmm_nx());
        }
    } else {                                           // shrink
        for (uint64_t a = new_end; a < old_end; a += 4096) {
            uint64_t p = vmm_get_phys_in(t->pml4, a);
            vmm_unmap_page_in(t->pml4, a);             // also flushes the TLB entry
            pmm_free_frame(p);
        }
    }
    t->brk = addr;
    return (int64_t)addr;
}

// SYS_GETPID(): the caller's task id.
static int64_t sys_getpid(void) {
    return sched_current()->id;
}

// SYS_SLEEP(ms): sleep for at least `ms` milliseconds. The timer ticks every
// 10 ms, so this rounds UP to whole ticks, plus one: we're already partway
// through the current tick, and waking early would break "at least".
// sleep(0) just gives up the rest of the time slice.
#define SLEEP_MAX_MS (24ull * 60 * 60 * 1000)      // one day per call

static int64_t sys_sleep(uint64_t ms) {
    if (ms > SLEEP_MAX_MS) return -EINVAL;
    if (ms == 0) { yield(); return 0; }
    uint64_t ticks = (ms + MS_PER_TICK - 1) / MS_PER_TICK;
    task_sleep_until(get_ticks() + ticks + 1);
    return 0;
}

// SYS_UPTIME(): milliseconds since boot, in steps of 10 ms. Never goes
// backwards - use it to measure how long something took.
static int64_t sys_uptime(void) {
    return (int64_t)(get_ticks() * MS_PER_TICK);
}

// SYS_TIME(): wall-clock time from the RTC, in seconds since 1970 (Unix time).
static int64_t sys_time(void) {
    return (int64_t)rtc_unix_time();
}

// SYS_SPAWN(path, argv): load the program at `path` and start it as a child
// of the caller, with the arguments in argv (a NULL-terminated array of
// strings, like main's). argv = NULL means just { path }.
// Returns the child's id, or -ENOENT (no such file), -ENOEXEC (not a valid
// program, or no memory to load it), -EAGAIN (too many tasks), -E2BIG (too
// many / too long arguments), -EINVAL (empty argv), -EFAULT / -ENAMETOOLONG
// (bad path or argv), -ENOMEM, -EIO.
#define MAX_TASKS 16        // every task costs ~17 KB of the 1 MB kernel heap

struct task* spawn_user_process(const uint8_t* image, uint64_t size,
                                int argc, char* const argv[]);   // main.c

// Copy a user argv[] into the kernel: the strings packed into buf (which
// holds USER_ARG_BYTES), ptrs[i] pointing at each. Returns argc or -errno.
static int copy_argv_from_user(uint64_t uargv, char* buf, char** ptrs) {
    int argc = 0;
    uint64_t used = 0;
    for (;;) {
        uint64_t uptr;
        if (copy_from_user(&uptr, uargv + (uint64_t)argc * 8, 8) != 0) return -EFAULT;
        if (uptr == 0) return argc;                     // the NULL at the end
        if (argc == USER_ARGS_MAX || used >= USER_ARG_BYTES) return -E2BIG;
        int len = strncpy_from_user(buf + used, uptr, USER_ARG_BYTES - used);
        if (len == -ENAMETOOLONG) return -E2BIG;        // ran out of room
        if (len < 0) return len;
        ptrs[argc++] = buf + used;
        used += (uint64_t)len + 1;
    }
}

static int64_t load_and_start(const char* name, int argc, char* const argv[]) {
    if (sched_task_count() >= MAX_TASKS) return -EAGAIN;

    struct vfs_file f;
    if (vfs_open(name, &f) != 0) return -ENOENT;
    uint8_t* image = (uint8_t*)kmalloc(f.size ? f.size : 1);
    if (!image) return -ENOMEM;
    if (vfs_read(&f, image, f.size) != (int)f.size) { kfree(image); return -EIO; }

    struct task* child = spawn_user_process(image, f.size, argc, argv);   // parent = us
    kfree(image);                       // elf_load copied what it needed
    if (!child) return -ENOEXEC;
    return child->id;
}

static int64_t sys_spawn(uint64_t upath, uint64_t uargv) {
    char path[PATH_MAX];
    int len = strncpy_from_user(path, upath, PATH_MAX);
    if (len < 0) return len;
    char* name = fat_name(path);

    // Copy the arguments in now: the child's stack is built from this copy,
    // never from the caller's memory.
    char* argv[USER_ARGS_MAX];
    char* argbuf = (char*)kmalloc(USER_ARG_BYTES);
    if (!argbuf) return -ENOMEM;
    int argc = 1;
    argv[0] = name;                     // argv = NULL: just the program name
    if (uargv) argc = copy_argv_from_user(uargv, argbuf, argv);

    int64_t ret;
    if (argc < 0)       ret = argc;
    else if (argc == 0) ret = -EINVAL;  // every program gets at least argv[0]
    else                ret = load_and_start(name, argc, argv);
    kfree(argbuf);
    return ret;
}

// No signals yet, but report a crash the Unix way: as the signal the CPU
// exception would have raised (the shell will print e.g. "Segmentation fault").
static int vector_to_signal(int vector) {
    switch (vector) {
        case 0: case 16: case 19: return 8;     // SIGFPE:  divide error, x87 / SIMD math
        case 6:                   return 4;     // SIGILL:  invalid opcode
        default:                  return 11;    // SIGSEGV: page fault, #GP, the rest
    }
}

// SYS_WAIT(pid, status): wait until child `pid` (or any child, pid = -1)
// exits, free it, and return its id. If status != NULL, store how it ended:
//   exited normally:  (exit code & 0xFF) << 8
//   killed by a fault: the signal number (low 7 bits)
// -ECHILD if there's no such child of ours, -EFAULT for a bad status pointer.
static int64_t sys_wait(uint64_t upid, uint64_t ustatus) {
    int pid = (int)upid;
    if (pid <= 0 && pid != -1) return -ECHILD;
    if (ustatus && !user_range_ok(ustatus, sizeof(int), 1))   // check BEFORE waiting
        return -EFAULT;

    int code, killed;
    int id = task_wait(pid, &code, &killed);    // sleeps until a child exits
    if (id < 0) return -ECHILD;

    if (ustatus) {
        int status = (killed >= 0) ? vector_to_signal(killed) : (code & 0xFF) << 8;
        if (copy_to_user(ustatus, &status, sizeof(status)) != 0) return -EFAULT;
    }
    return id;
}

// SYS_READDIR(fd, ent): fill *ent with the next entry of the directory open
// on fd. Returns 1 (got one), 0 (no more entries), or -EBADF / -ENOTDIR /
// -EFAULT / -EIO.
static int64_t sys_readdir(uint64_t fd, uint64_t uent) {
    struct file* f = fd_get(sched_current()->fds, (int64_t)fd);
    if (!f) return -EBADF;
    if (f->kind != FILE_DIR) return -ENOTDIR;
    if (!user_range_ok(uent, sizeof(struct dirent_abi), 1)) return -EFAULT;

    struct fat32_entry e;
    int r = vfs_readdir(f->offset, &e);
    if (r < 0)  return -EIO;
    if (r == 0) return 0;                               // past the last entry

    // Zero the whole struct first: the padding and the unused end of name[]
    // would otherwise carry old kernel stack bytes out to the program.
    struct dirent_abi out;
    uint8_t* raw = (uint8_t*)&out;
    for (uint64_t i = 0; i < sizeof(out); i++) raw[i] = 0;
    out.size = e.size;
    out.type = e.is_dir ? DT_DIR : DT_REG;
    for (int i = 0; i < 12 && e.name[i]; i++) out.name[i] = e.name[i];

    if (copy_to_user(uent, &out, sizeof(out)) != 0) return -EFAULT;
    f->offset++;
    return 1;
}

// SYS_UNLINK(path): delete a file. Programs that still have it open keep
// reading and writing it; its space is freed when the last one closes it.
// Returns 0, or -ENOENT / -EISDIR / -EFAULT / -ENAMETOOLONG / -EIO.
static int64_t sys_unlink(uint64_t upath) {
    char path[PATH_MAX];
    int len = strncpy_from_user(path, upath, PATH_MAX);
    if (len < 0) return len;
    char* name = fat_name(path);
    if (name[0] == '\0' || (name[0] == '.' && name[1] == '\0')) return -EISDIR;   // "/"
    return vfs_unlink(name);
}

// The C dispatcher. Reads the syscall number and args from the saved frame,
// and writes the return value back into the frame's rax slot.
void syscall_dispatch(struct interrupt_frame* frame) {
    uint64_t num = frame->rax;   // syscall number
    uint64_t a1  = frame->rdi;   // arg1
    uint64_t a2  = frame->rsi;   // arg2
    uint64_t a3 = frame->rdx; // arg3 (unused for now)

    int64_t ret = -1;

    switch (num) {
        case SYS_WRITE:
            ret = sys_write(a1, a2, a3);
            break;
        case SYS_EXIT:
            task_exit_with((int)a1);          // does not return
            break;
        case SYS_OPEN:
            ret = sys_open(a1, a2);
            break;
        case SYS_READ:
            ret = sys_read(a1, a2, a3);
            break;
        case SYS_CLOSE:
            ret = sys_close(a1);
            break;
        case SYS_BRK:
            ret = sys_brk(a1);
            break;
        case SYS_GETPID:
            ret = sys_getpid();
            break;
        case SYS_SLEEP:
            ret = sys_sleep(a1);
            break;
        case SYS_UPTIME:
            ret = sys_uptime();
            break;
        case SYS_TIME:
            ret = sys_time();
            break;
        case SYS_SPAWN:
            ret = sys_spawn(a1, a2);
            break;
        case SYS_WAIT:
            ret = sys_wait(a1, a2);
            break;
        case SYS_READDIR:
            ret = sys_readdir(a1, a2);
            break;
        case SYS_UNLINK:
            ret = sys_unlink(a1);
            break;
        default:
            ret = -ENOSYS;
            break;
    }

    frame->rax = (uint64_t)ret;   // return value goes back to user in rax
}

void syscall_init(void) {
    // 0xEE = present, DPL 3, 64-bit interrupt gate.
    //   0x8E was DPL 0; the 0x60 difference sets DPL=3 so Ring 3 may call int 0x80.
    set_gate_external(0x80, (void*)syscall_entry, 0xEE);
    kprintf("Syscall interface installed (int 0x80, DPL 3).\n");
}