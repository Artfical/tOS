/* Threads and programs that open things at the same moment: every open has a number of its own, every connection reaches the server */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile int bad;

static void *opener(void *arg)
{
    int me = (int)(long)arg;
    char path[64], b[16];
    snprintf(path, sizeof(path), "/tmp/fdrace.%d.%d", getpid(), me);
    for (int i = 0; i < 1500; i++) {
        int f = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600), p[2], d, s, e;
        if (f < 0 || write(f, &me, 4) != 4) { bad++; break; }
        if (pipe(p)) { bad++; break; }
        d = dup(f); s = socket(AF_UNIX, SOCK_STREAM, 0); e = eventfd((unsigned)me + 1, 0);
        struct stat a, c;
        int got = -1;
        if (d < 0 || s < 0 || e < 0 || fstat(f, &a) || fstat(d, &c) || a.st_ino != c.st_ino) bad++;
        if (pread(d, &got, 4, 0) != 4 || got != me) bad++;
        if (write(p[1], &i, 4) != 4 || read(p[0], &got, 4) != 4 || got != i) bad++;
        if (read(e, b, 8) != 8 || b[0] != (char)(me + 1)) bad++;
        if (close(f) || close(d) || close(p[0]) || close(p[1]) || close(s) || close(e)) bad++;
    }
    unlink(path);
    return 0;
}

int main(void)
{
    int fails = 0;
    pthread_t t[6];
    for (long i = 0; i < 6; i++) pthread_create(&t[i], 0, opener, (void *)i);
    for (int i = 0; i < 6; i++) pthread_join(t[i], 0);
    if (bad) { printf("fdrace: FAIL threads got each other's descriptors (%d)\n", bad); fails++; }

    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof(a.sun_path), "/tmp/fdrace.%d", getpid());
    unlink(a.sun_path);
    int l = socket(AF_UNIX, SOCK_STREAM, 0);
    if (bind(l, (void *)&a, sizeof(a)) || listen(l, 8)) { printf("fdrace: FAIL listen\n"); return 1; }
    pid_t c[6];
    for (int k = 0; k < 6; k++) if (!(c[k] = fork())) {
        alarm(60);
        for (int i = 0; i < 200; i++) {
            int s = socket(AF_UNIX, SOCK_STREAM, 0), v = k * 1000 + i, w = 0;
            while (connect(s, (void *)&a, sizeof(a))) { if (errno != EAGAIN) _exit(2); usleep(500); }
            if (write(s, &v, 4) != 4 || read(s, &w, 4) != 4 || w != v + 1) _exit(3);
            close(s);
        }
        _exit(0);
    }
    alarm(90);
    for (int i = 0; i < 1200; i++) {
        int s = accept(l, 0, 0), v;
        if (s < 0 || read(s, &v, 4) != 4) { fails++; break; }
        v++;
        if (write(s, &v, 4) != 4) fails++;
        close(s);
    }
    for (int k = 0; k < 6; k++) { int st; waitpid(c[k], &st, 0); if (st) { printf("fdrace: FAIL a client ended with %x\n", st); fails++; } }
    unlink(a.sun_path);
    if (fails) printf("fdrace: %d FAILED\n", fails); else printf("fdrace: all passed\n");
    return fails != 0;
}
