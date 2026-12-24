/* Writing more than a pipe or a socket holds: a descriptor that blocks takes all of it, one that does not says how much; a short write is never split */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

static int fails;
#define OK(c, what) do { if (!(c)) { printf("pipetest: FAIL %s (errno %d)\n", what, errno); fails++; } } while (0)
#define BIG 300000

static void whole(int rd, int wr, const char *what, int vec)
{
    static unsigned char b[BIG], got[BIG];
    for (int i = 0; i < BIG; i++) b[i] = (unsigned char)(i * 7 + i / 256);
    pid_t pid = fork();
    if (!pid) {
        close(rd);
        struct iovec v[3] = { { b, 10 }, { b + 10, 200000 }, { b + 200010, BIG - 200010 } };
        ssize_t n = vec ? writev(wr, v, 3) : write(wr, b, BIG);
        _exit(n == BIG ? 0 : 1);
    }
    close(wr);
    int n = 0, r;
    while ((r = (int)read(rd, got + n, (size_t)(BIG - n < 5000 ? BIG - n : 5000))) > 0) { n += r; if (n % 50000 < 5000) usleep(3000); }
    int st;
    waitpid(pid, &st, 0);
    OK(WIFEXITED(st) && WEXITSTATUS(st) == 0, what);
    OK(n == BIG && !memcmp(b, got, BIG), "and all of it arrives as it was");
    close(rd);
}

int main(void)
{
    int p[2];
    signal(SIGPIPE, SIG_IGN);
    for (int vec = 0; vec < 2; vec++) {
        if (pipe(p)) return 1;
        whole(p[0], p[1], vec ? "writev() to a pipe takes all" : "write() to a pipe takes all", vec);
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, p)) return 1;
        whole(p[0], p[1], vec ? "writev() to a socket takes all" : "write() to a socket takes all", vec);
    }
    if (pipe2(p, O_NONBLOCK)) return 1;
    char b[4096] = { 0 };
    long n = 0, r;
    while ((r = write(p[1], b, 1000)) > 0) { OK(r == 1000, "a short write is not split"); n += r; }
    OK(r < 0 && errno == EAGAIN && n >= 60000, "a full pipe says so");
    struct pollfd f = { p[1], POLLOUT, 0 };
    OK(poll(&f, 1, 0) == 0, "and is not writable");
    OK(read(p[0], b, 4096) == 4096 && read(p[0], b, 4096) == 4096 && poll(&f, 1, 0) == 1 && (f.revents & POLLOUT), "until there is room");
    close(p[0]);
    OK(write(p[1], b, 1) < 0 && errno == EPIPE, "nobody reads: EPIPE");
    if (fails) printf("pipetest: %d FAILED\n", fails); else printf("pipetest: all passed\n");
    return fails != 0;
}
