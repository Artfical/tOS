/* 32-bit code inside a 64-bit program, as Wine runs 32-bit Windows programs: each thread has a segment of its own under the same selector
 * (set_thread_area), jumps to 32-bit code through selector 0x23, reads its own mark through %fs while the others run, faults there, and comes back.
 *   gcc -O1 -static -no-pie -fno-stack-protector -pthread wowtest.c -o wowtest */
#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>
#define N 6
struct thr { uint64_t rsp; uint32_t sel, pad; uint32_t esp, pad2; uint32_t mark, done; uint64_t fsbase; uint32_t loops, wrong; uint32_t seg[16]; uint8_t stack[4096], alt[65536]; } __attribute__((aligned(64)));
static struct thr T[N];
static volatile int faults, badcs;
extern void go32(struct thr *);
extern char fault32[];
asm(".text\n.global go32\ngo32: push %rbx\n push %rbp\n push %r12\n push %r13\n push %r14\n push %r15\n"
    " mov %rsp,0(%rdi)\n mov %rdi,%rbx\n mov 16(%rdi),%esp\n mov $0x2b,%eax\n mov %eax,%ds\n mov %eax,%es\n mov 8(%rdi),%eax\n mov %eax,%fs\n ljmp *far32\n"
    "far32: .long code32\n .word 0x23\n"
    ".code32\ncode32: mov 40(%ebx),%ecx\n1: mov %fs:0,%eax\n cmp %eax,24(%ebx)\n je 2f\n incl 44(%ebx)\n2: dec %ecx\n jnz 1b\n"
    " xor %edx,%edx\n.global fault32\nfault32: mov (%edx),%eax\n mov %fs:0,%eax\n cmp %eax,24(%ebx)\n jne 3f\n incl 28(%ebx)\n3: ljmp $0x33,$back64\n"
    ".code64\nback64: mov %ebx,%ebx\n mov 0(%rbx),%rsp\n mov $158,%eax\n mov $0x1002,%edi\n mov 32(%rbx),%rsi\n syscall\n"
    " pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %rbp\n pop %rbx\n ret\n");
static void on_fault(int s, siginfo_t *si, void *v)
{
    ucontext_t *u = v;
    struct thr *t = (void *)(uintptr_t)(uint32_t)u->uc_mcontext.gregs[REG_RBX];
    (void)s;
    if ((u->uc_mcontext.gregs[REG_CSGSFS] & 0xFFFF) != 0x23) badcs++;
    if (u->uc_mcontext.gregs[REG_RIP] != (long)fault32 || si->si_addr) _exit(99);
    __sync_fetch_and_add(&faults, 1);
    u->uc_mcontext.gregs[REG_RIP] += 2;
    asm volatile("mov %0,%%fs" : : "r"(t->sel));             /* what Wine does before it goes back to 32-bit code */
}
static int set_area(struct thr *t, int entry)
{
    static uint32_t d[N][4]; uint32_t *q = d[t - T]; int r;
    q[0] = (uint32_t)entry; q[1] = (uint32_t)(uintptr_t)t->seg; q[2] = ~0u; q[3] = 0x41;
    asm volatile("int $0x80" : "=a"(r) : "a"(243), "b"((uint32_t)(uintptr_t)q) : "memory", "cc");
    return r ? r : (int)q[0];
}
static int entry0;
static void *run(void *p)
{
    struct thr *t = p; int e = set_area(t, entry0 ? entry0 : -1);
    if (!entry0) entry0 = e;
    if (e < 0 || e != entry0) { printf("WOW set_thread_area %d\n", e); return 0; }
    t->sel = (uint32_t)(e << 3 | 3); t->mark = t->seg[0] = 0xABC000 + (uint32_t)(t - T); t->esp = (uint32_t)(uintptr_t)(t->stack + 4080);
    stack_t ss = { .ss_sp = t->alt, .ss_size = sizeof(t->alt) }; sigaltstack(&ss, 0);
    syscall(SYS_arch_prctl, 0x1003, &t->fsbase);
    for (int i = 0; i < 20; i++) { t->loops = 3000000; go32(t); if (i % 5 == 0) usleep(1000); }
    return 0;
}
int main(void)
{
    struct sigaction sa = { .sa_sigaction = on_fault, .sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER }; sigaction(SIGSEGV, &sa, 0);
    pthread_t th[N]; uint32_t done = 0, wrong = 0;
    run(&T[0]); memset(&T[0].done, 0, 4);
    int f0 = faults; faults = 0;
    for (int i = 0; i < N; i++) pthread_create(&th[i], 0, run, &T[i]);
    for (int i = 0; i < N; i++) { pthread_join(th[i], 0); done += T[i].done; wrong += T[i].wrong; }
    pid_t k = fork();                                        /* a child keeps the segment */
    if (!k) { T[0].done = 0; T[0].loops = 10; go32(&T[0]); _exit(T[0].done == 1 && !T[0].wrong ? 0 : 1); }
    int st = -1; waitpid(k, &st, 0);
    printf("wowtest: alone %d, threads %u of %d, faults %d, wrong %u, bad cs %d, child %d, selector 0x%x\n", f0, done, N * 20, faults, wrong, badcs, st, T[0].sel);
    printf(f0 == 20 && done == N * 20 && faults == N * 20 && !wrong && !badcs && !st ? "wowtest: all passed\n" : "wowtest: FAIL\n");
    return 0;
}
