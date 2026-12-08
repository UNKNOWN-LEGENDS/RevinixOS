#include "sched.h"
#include "../mm/heap.h"
#include "../kprintf.h"
#include <stdint.h>
#include "../mm/vmm.h"
#include "../arch/x86_64/gdt.h"
#include "../arch/x86_64/fpu.h"
#include "../arch/x86_64/irqflags.h"
#include "../arch/x86_64/timer.h"

#define STACK_SIZE 16384       // 16 KB kernel stack per task

extern void context_switch(uint64_t* save_old_rsp, uint64_t new_rsp);
extern void task_entry_trampoline(void);
extern void user_entry_trampoline(void);

static struct task* current   = NULL;
static struct task* task_list = NULL;   // circular
static int next_id = 0;

void task_reap(struct task* t) {
    if (!t || t == task_list) return;   // never reap the boot task

    uint64_t flags = irq_save();           // timer walks this list; edit atomically
    struct task* p = task_list;
    while (p->next != t && p->next != task_list) p = p->next;
    if (p->next == t) p->next = t->next;   // splice t out
    irq_restore(flags);

    uint64_t frames = 0;
    if (t->pml4 && t->pml4 != vmm_kernel_pml4())
        frames = vmm_destroy_address_space(t->pml4);
    kprintf("[task %d reaped: %d frames freed]\n", t->id, (int)frames);

    fd_table_close_all(t->fds);     //close anything the program left open
    fpu_free_state(t->fpu);
    kfree(t->stack_base);
    kfree(t);
}

// Register the currently-executing boot context as the first task.
// It already runs on a real stack, so it needs no primed stack.
void sched_init(void) {
    struct task* boot = (struct task*)kmalloc(sizeof(struct task));
    boot->id = next_id++;
    boot->state = TASK_RUNNING;
    boot->stack_base = NULL;     // boot stack isn't heap-allocated
    boot->pml4 = vmm_kernel_pml4();
    boot->kstack_top = tss_get_rsp0();
    boot->fpu = fpu_alloc_state();
    fd_table_init(boot->fds);
    boot->parent = NULL;
    boot->next = boot;           // circle of one
    task_list = boot;
    current = boot;
}

struct task* task_create(void (*entry)(void)) {
    struct task* t = (struct task*)kmalloc(sizeof(struct task));
    uint8_t* stack = (uint8_t*)kmalloc(STACK_SIZE);

    // 16-byte align the stack top (System V ABI needs it for C entry)
    uint64_t top = ((uint64_t)stack + STACK_SIZE) & ~0xFULL;
    uint64_t* sp = (uint64_t*)top;

    // Build a fake initial frame. Order (high -> low address):
    //   [ task_exit ]  <- entry returns here when it finishes
    //   [ entry     ]  <- context_switch's `ret` lands here
    //   [ rbp=0     ]
    //   [ rbx=0     ]
    //   [ r12=0     ]
    //   [ r13=0     ]
    //   [ r14=0     ]
    //   [ r15=0     ]  <- rsp points here
    *(--sp) = (uint64_t)task_exit;   // safety net if entry ever returns
    *(--sp) = (uint64_t)entry;       // first resume jumps here ; trampoline pops this into rax
    *(--sp) = (uint64_t)task_entry_trampoline;  //context_switch ret lands here
    *(--sp) = 0;  // rbp
    *(--sp) = 0;  // rbx
    *(--sp) = 0;  // r12
    *(--sp) = 0;  // r13
    *(--sp) = 0;  // r14
    *(--sp) = 0;  // r15

    t->rsp = (uint64_t)sp;
    t->stack_base = stack;
    t->pml4 = vmm_create_address_space();
    t->kstack_top = top;
    t->id = next_id++;
    t->state = TASK_READY;
    t->fpu = fpu_alloc_state();
    t->exit_code = 0;
    t->killed_by = -1;
    fd_table_init(t->fds);      // fd 0, 1, 2 -> console
    t->brk_start = t->brk = 0;
    t->parent = current;        // the creator collects our exit code

    // append to the circular list (preserve creation order)
    struct task* p = task_list;
    while (p->next != task_list) p = p->next;
    p->next = t;
    t->next = task_list;

    return t;
}

struct task* task_create_user(uint64_t entry, uint64_t pml4, uint64_t user_stack_top) {
    struct task* t = (struct task*)kmalloc(sizeof(struct task));
    uint8_t* kstack = (uint8_t*)kmalloc(STACK_SIZE);
    uint64_t top = ((uint64_t)kstack + STACK_SIZE) & ~0xFULL;
    uint64_t* sp = (uint64_t*)top;

    // Frame so context_switch's 'ret' lands in user_entry_trampoline, which
    // pops these two and iretqs to Ring 3.
    *(--sp) = user_stack_top;           // -> rsi in the trampoline
    *(--sp) = entry;                    // -> rdi in the trampoline
    *(--sp) = (uint64_t)user_entry_trampoline;  // context_switch ret target
    *(--sp) = 0;        //rbp
    *(--sp) = 0;        //rbx
    *(--sp) = 0;        //r12
    *(--sp) = 0;        //r13
    *(--sp) = 0;        //r14
    *(--sp) = 0;        //r15

    t->rsp = (uint64_t)sp;
    t->stack_base = kstack;
    t->pml4 = pml4;
    t->kstack_top = top;
    t->id = next_id++;
    t->state = TASK_READY;
    t->fpu = fpu_alloc_state();

    t->exit_code = 0;
    t->killed_by = -1;
    fd_table_init(t->fds);      // fd 0, 1, 2 -> console
    t->brk_start = t->brk = 0;
    t->parent = current;        // the creator collects our exit code

    struct task* p = task_list;
    while (p->next != task_list) p = p->next;
    p->next = t;
    t->next = task_list;
    return t;
}

// Can it run right now? A sleeper whose wake-up tick has come becomes READY here,
// so sleeping tasks need no separate timer list. Interrupts must be off.
static int task_runnable(struct task* t) {
    if (t->state == TASK_SLEEPING && get_ticks() >= t->wake_tick)
        t->state = TASK_READY;
    return t->state == TASK_READY || t->state == TASK_RUNNING;
}

// Interrupts must be OFF for the whole switch. yield() calls this with them
// on; if the timer fired halfway (after `current = next` but before
// context_switch), its nested schedule() would treat `next` as the running
// task and save the WRONG stack pointer into it -> a corrupted task.
// Each task saves its own RFLAGS here and restores them when it is
// switched back to, right after context_switch returns.
void schedule(void) {
    uint64_t flags = irq_save();
    if (!current) { irq_restore(flags); return; }

    struct task* prev = current;
    struct task* next = prev->next;

    // skip finished tasks
    while (next != prev && !task_runnable(next))
        next = next->next;

    if (next == prev) { irq_restore(flags); return; }    // nobody else runnable; keep running prev

    if (prev->state == TASK_RUNNING) prev->state = TASK_READY;
    next->state = TASK_RUNNING;
    current = next;

    if (next->pml4 != prev->pml4)
        vmm_switch_address_space(next->pml4);   // enter next's address space
    tss_set_rsp0(next->kstack_top);

    fpu_save(prev->fpu);
    fpu_restore(next->fpu);

    context_switch(&prev->rsp, next->rsp);
    // execution resumes here when someone later switches back to prev
    irq_restore(flags);
}

void yield(void) {
    schedule();
}

// Take the current task off the CPU until the timer reaches `tick`. The
// scheduler skips it meanwhile, so other tasks get all the time.
void task_sleep_until(uint64_t tick) {
    uint64_t flags = irq_save();
    current->wake_tick = tick;
    current->state = TASK_SLEEPING;
    while (!task_runnable(current)) {
        schedule();                         // returns once we're picked again...
        if (!task_runnable(current))        // ...or at once if nobody else can run:
            __asm__ volatile ("sti; hlt; cli");   // then idle until the next tick
    }
    current->state = TASK_RUNNING;
    irq_restore(flags);
}

struct task* sched_current(void) {
    return current;
}

void task_exit_with(int code) {
    __asm__ volatile ("cli");    // the task list must not change under us
    current->exit_code = code;

    // Our children outlive us: hand them to the boot task ("init"), which
    // reaps them. If one has already finished, init must hear about it now:
    // that child will never exit again to wake it.
    struct task* init = task_list;
    int finished_orphan = 0;
    struct task* p = task_list;
    do {
        if (p->parent == current) {
            p->parent = init;
            if (p->state == TASK_DONE) finished_orphan = 1;
        }
        p = p->next;
    } while (p != task_list);
    if (finished_orphan && init->state == TASK_WAITING && init->wait_id == -1)
        init->state = TASK_READY;

    // Wake our parent if it's waiting for us.
    struct task* par = current->parent;
    if (par && par->state == TASK_WAITING &&
        (par->wait_id == -1 || par->wait_id == current->id))
        par->state = TASK_READY;

    current->state = TASK_DONE;
    schedule();                  // switch away for good
    // Only reached if nobody else could run right now (everyone sleeps or
    // waits). Idle with interrupts ON: the next tick switches us away for good.
    for (;;) __asm__ volatile ("sti; hlt");
}

// Kernel tasks end here when their entry function returns (task_entry.asm
// and the safety-net return address call it with no arguments).
void task_exit(void) {
    task_exit_with(0);
}

// A finished child of the current task matching pid (-1 = any), or NULL.
// *exists says whether any matching child exists at all, finished or not.
static struct task* find_done_child(int pid, int* exists) {
    *exists = 0;
    struct task* p = task_list;
    do {
        if (p->parent == current && (pid == -1 || p->id == pid)) {
            *exists = 1;
            if (p->state == TASK_DONE) return p;
        }
        p = p->next;
    } while (p != task_list);
    return NULL;
}

int task_wait(int pid, int* exit_code, int* killed_by) {
    uint64_t flags = irq_save();
    struct task* child;
    int exists;
    while (!(child = find_done_child(pid, &exists))) {
        if (!exists) { irq_restore(flags); return -1; }   // nothing to wait for
        current->wait_id = pid;
        current->state = TASK_WAITING;      // off the CPU until a child exits
        schedule();
        if (current->state == TASK_WAITING) // nobody else could run:
            __asm__ volatile ("sti; hlt; cli");   // idle until an interrupt
    }
    current->state = TASK_RUNNING;
    int id = child->id;
    *exit_code = child->exit_code;
    *killed_by = child->killed_by;
    irq_restore(flags);
    task_reap(child);
    return id;
}

// Tasks whose parent exited were handed to the boot task. It calls this
// from its idle loop to free the ones that have finished.
void sched_reap_orphans(void) {
    if (current != task_list) return;
    for (;;) {
        uint64_t flags = irq_save();
        struct task* p = task_list->next;
        while (p != task_list && !(p->parent == task_list && p->state == TASK_DONE))
            p = p->next;
        irq_restore(flags);
        if (p == task_list) return;           // none left
        kprintf("[orphan task %d exited with code %d]\n", p->id, p->exit_code);
        task_reap(p);
    }
}

int sched_task_count(void) {
    uint64_t flags = irq_save();
    int n = 0;
    struct task* p = task_list;
    do { n++; p = p->next; } while (p != task_list);
    irq_restore(flags);
    return n;
}

void task_kill(int vector) {
    current->killed_by = vector;
    task_exit_with(-1);
}

int sched_has_other_runnable(void) {
    struct task* p = current->next;
    while (p != current) {
        if (p->state != TASK_DONE) return 1;
        p = p->next;
    }
    return 0;
}

// new tasks first land here. we enable interrupts (which were disabled when the timer IRQ switched us in) before running the real entry.
static void task_trampoline(void (*entry)(void)) {
    __asm__ volatile ("sti");
    entry();
    task_exit();
}