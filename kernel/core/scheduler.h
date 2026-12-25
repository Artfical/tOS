#ifndef SCHEDULER_H
#define SCHEDULER_H

#include <stdint.h>
#include "isr.h"

#define TASK_STATE_READY    0
#define TASK_STATE_RUNNING  1
#define TASK_STATE_SLEEPING 2
#define TASK_STATE_ZOMBIE   3

#define TASK_NAME_MAX   32
#define KERNEL_STACK_SZ 65536
#define MAX_TASKS       320

typedef struct task {
    uint64_t esp;           /* the kernel stack pointer of a task that is not running: its registers_t frame */
    uint32_t pid;
    uint32_t state;
    uint32_t sleep_ticks;
    uint32_t cpu_ticks;
    uint32_t in_use;
    uint32_t no_preempt;
    int user_thread;
    uint32_t thread_group;
    uint64_t clear_tid;
    uint64_t fs_base;       /* a 64-bit program's thread pointer (arch_prctl, clone) */
    uint64_t sig_tpending;  /* signals sent to this thread alone (tgkill) */
    uint64_t gs_base;       /* its GS base (arch_prctl ARCH_SET_GS: Wine keeps the thread's TEB there) */
    uint64_t sig_blocked;   /* signals this thread does not take now (bit n-1 = signal n) */
    uint64_t alt_sp, alt_size;   /* sigaltstack: where this thread's SA_ONSTACK handlers run (alt_size 0: none) */
    uint32_t alt_flags;
    uint64_t saved_sigmask; /* rt_sigsuspend: the mask to put back once the signal's handler is set up (and by its sigreturn) */
    int      has_saved_sigmask;
    uint64_t futex_addr;
    uint64_t futex_phys;                /* a futex in a MAP_SHARED page: its physical address (programs sharing it wake each other) */
    uint64_t futex_deadline_ms;
    uint32_t futex_waiting;
    int32_t futex_result;
    struct { uint32_t base, limit, flags; } tls[3];          /* set_thread_area: 32-bit code's segments, as asked for */
    uint64_t tls_desc[3];                                    /* and as the processor wants them (0 = none) */
    struct task *next;
    uint8_t *kernel_stack;
    char name[TASK_NAME_MAX];
    void *user_data;
    uint32_t uid, gid;      /* whose credentials the task runs with (0 = root / kernel) */
    uint64_t *pgdir;        /* the address space of a user process (NULL = the kernel's) */
    void *proc;             /* the process this task is, if any (see proc.h) */
    uint8_t fpu_state[512] __attribute__((aligned(16)));
    uint64_t cpu_cycles;     /* how long it has run (TSC) */
    uint64_t start_ms;       /* since when it is there (uptime) */
    int nofollow;            /* vfs_lstat is looking (vfs.c) */
} task_t;

void scheduler_init(void);
int  task_spawn(void (*entry)(void), const char *name);
/* Starts a task that is a user process: it gets its own address space, inherits the spawner's credentials and
 * terminal window, and is fully set up before the scheduler can first pick it. */
int  task_spawn_proc(void (*entry)(void), const char *name, void *proc, uint64_t *pgdir, uint32_t uid, uint32_t gid);   /* uid/gid 0xFFFFFFFF = the spawner's */
int  task_spawn_user_thread(const registers_t *parent_regs, uint64_t child_stack,
                            void *proc, uint64_t *pgdir, uint32_t thread_group,
                            uint64_t clear_tid);
/* fork: a new process's first thread, returning from the same system call with 0 in its own
 * address space; `fpu` is the caller's FPU/SSE state at the call */
int  task_spawn_fork(const registers_t *parent_regs, const uint8_t *fpu, void *proc, uint64_t *pgdir,
                     uint64_t child_stack);
int  task_kill_group(uint32_t thread_group, task_t *except);
int task_group_tids(uint32_t thread_group, uint32_t *out, int max);
uint32_t task_group_count(uint32_t thread_group);       /* the program's threads that have not ended */
int  task_futex_wait(uint64_t user_addr, uint32_t expected, uint64_t deadline_ms);
int  task_futex_wake(uint64_t user_addr, uint32_t count);
task_t *task_by_pid(uint32_t pid);
void scheduler_debug_dump(void);
void task_yield(void);
void task_exit(void);
void task_sleep(uint32_t ms);
uint64_t timer_handler(uint64_t esp);
void task_preempt_disable(void);
void task_preempt_enable(void);
task_t *task_current(void);
void     task_set_userdata(void *p);
void    *task_get_userdata(void);
uint32_t task_count(void);
uint32_t task_get_ticks(void);
int      task_kill(uint32_t pid);
uint32_t task_get_pid(void);
const char *task_get_name(uint32_t pid);
uint32_t task_get_state(uint32_t pid);
uint32_t task_get_cpu_ticks(uint32_t pid);
uint64_t task_group_cpu_ms(uint32_t thread_group);       /* how long a program's threads have run (0: the idle task) */
void     task_get_cred(uint32_t *uid, uint32_t *gid);
void     task_set_cred(uint32_t uid, uint32_t gid);
uint32_t task_get_uid(uint32_t pid);
void     task_foreach(void (*callback)(uint32_t pid, const char *name, uint32_t state));

#endif
