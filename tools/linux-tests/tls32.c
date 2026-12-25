/* threads of a 32-bit program, each with thread-local variables (the %gs segment): gcc -m32 -static -pthread
 * -Wl,-Ttext-segment=0x80000000 tls32.c -o tls32 (tOS keeps 32-bit programs of its own there) */
#include <pthread.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
#define N 24
static __thread volatile int mine, other[50];
static volatile int wrong, ran;
static void *run(void *p)
{
    int n = (int)(long)p;
    mine = n; other[49] = -n;
    for (int k = 0; k < 40; k++) { for (int i = 0; i < 100000; i++) if (mine != n || other[49] != -n) __sync_fetch_and_add(&wrong, 1); if (k % 10 == 0) usleep(500); }
    __sync_fetch_and_add(&ran, 1);
    return 0;
}
int main(void)
{
    pthread_t t[N]; int made = 0, st = -1;
    mine = 1000;
    for (int i = 0; i < N; i++) made += !pthread_create(&t[i], 0, run, (void *)(long)(i + 1));
    pid_t k = fork(); if (!k) _exit(mine == 1000 ? 0 : 1);
    waitpid(k, &st, 0);
    for (int i = 0; i < made; i++) pthread_join(t[i], 0);
    printf("tls32: %d threads made, %d ran, %d wrong, main %d, child %d\n", made, ran, wrong, mine, st);
    printf(made == N && ran == N && !wrong && mine == 1000 && !st ? "tls32: all passed\n" : "tls32: FAIL\n");
    return 0;
}
