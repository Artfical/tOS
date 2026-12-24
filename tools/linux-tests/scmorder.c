/* Descriptors sent over a socket stay with their own message, as on Linux: queued up before anyone reads, read with too much room, passed over by
 * read(), and closed when the other end goes away. On a socketpair and on a named socket. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int fails;
static const char *kind;
#define OK(c, what) do { if (!(c)) { printf("scmorder %s: FAIL %s (errno %d)\n", kind, what, errno); fails++; } } while (0)

static int ends(int named, int sv[2])
{
    if (!named) return socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof(a.sun_path), "/tmp/scmorder.%d", getpid());
    unlink(a.sun_path);
    int l = socket(AF_UNIX, SOCK_STREAM, 0);
    if (bind(l, (void *)&a, sizeof(a)) || listen(l, 4)) return -1;
    sv[0] = socket(AF_UNIX, SOCK_STREAM, 0);
    if (connect(sv[0], (void *)&a, sizeof(a))) return -1;
    sv[1] = accept(l, 0, 0);
    close(l);
    unlink(a.sun_path);
    return sv[1] < 0 ? -1 : 0;
}

static int sendn(int s, const char *data, int len, const int *fds, int n)
{
    char ctl[256] = { 0 };
    struct iovec v = { (void *)data, (size_t)len };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
    if (n) {
        m.msg_control = ctl; m.msg_controllen = CMSG_SPACE(4 * n);
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = CMSG_LEN(4 * n);
        memcpy(CMSG_DATA(c), fds, 4 * n);
    }
    return (int)sendmsg(s, &m, 0);
}

/* reads up to len bytes in two pieces; the number of descriptors in *n */
static int recvn(int s, char *buf, int len, int *fds, int room, int *n, int *flags)
{
    char ctl[256] = { 0 };
    int half = len > 1 ? len / 2 : len;
    struct iovec v[2] = { { buf, (size_t)half }, { buf + half, (size_t)(len - half) } };
    struct msghdr m = { .msg_iov = v, .msg_iovlen = 2, .msg_control = ctl, .msg_controllen = room ? CMSG_SPACE(4 * room) : 0 };
    int r = (int)recvmsg(s, &m, MSG_CMSG_CLOEXEC);
    *n = 0;
    *flags = m.msg_flags;
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    if (r >= 0 && c && c->cmsg_type == SCM_RIGHTS) { *n = (int)((c->cmsg_len - CMSG_LEN(0)) / 4); memcpy(fds, CMSG_DATA(c), 4 * *n); }
    return r;
}

static int same(int fd, int wr) { char c = 0; return write(fd, "k", 1) == 1 && read(wr, &c, 1) == 1 && c == 'k'; }

static void *sender(void *arg)
{
    int s = *(int *)arg;
    for (int i = 0; i < 300; i++) {
        int p[2];
        if (pipe(p)) { fails++; break; }
        char d[8] = { 0 };
        memcpy(d, &p[1], 4);
        if (write(p[1], d, 8) != 8 || sendn(s, d, 8, p, 1) != 8) fails++;     /* the message says what is in the pipe that comes with it */
        close(p[0]); close(p[1]);
    }
    return 0;
}

static void run(int named)
{
    int sv[2], p[3][2], fds[16], n, fl, r;
    char b[128];
    kind = named ? "named" : "pair";
    for (int i = 0; i < 3; i++) if (pipe(p[i])) { perror("pipe"); fails++; return; }

    /* two short messages before anyone reads; the reader's control buffer has room for two descriptors (CMSG_SPACE rounds up): Wine */
    if (ends(named, sv)) { perror("ends"); fails++; return; }
    sendn(sv[0], "11111111", 8, &p[0][1], 1); sendn(sv[0], "22222222", 8, &p[1][1], 1);
    r = recvn(sv[1], b, 8, fds, 1, &n, &fl); OK(r == 8 && b[0] == '1' && n == 1 && same(fds[0], p[0][0]), "first of two");
    OK(n == 1 && (fcntl(fds[0], F_GETFD) & FD_CLOEXEC), "close on exec"); if (n) close(fds[0]);
    r = recvn(sv[1], b, 8, fds, 1, &n, &fl); OK(r == 8 && b[0] == '2' && n == 1 && same(fds[0], p[1][0]), "second of two"); if (n) close(fds[0]);

    /* read with much room: it stops where a message with descriptors ends */
    sendn(sv[0], "aa", 2, 0, 0); sendn(sv[0], "bbb", 3, &p[0][1], 1); sendn(sv[0], "cccc", 4, 0, 0); sendn(sv[0], "ddddd", 5, &p[1][1], 1);
    int got[3] = { 0 }, nf = 0, all = 0; char text[64] = "";
    while (all < 14) {
        r = recvn(sv[1], b, 100, fds, 8, &n, &fl);
        if (r <= 0) break;
        memcpy(text + all, b, r); all += r;
        if (n) { OK(b[r - 1] == (nf ? 'd' : 'b') && n == 1 && same(fds[0], p[nf][0]), "with its own message"); nf++; for (int i = 0; i < n; i++) close(fds[i]); }
    }
    (void)got;
    OK(nf == 2 && !strcmp(text, "aabbbccccddddd"), "all of the stream");

    /* more than there is room for: some are lost, and it says so */
    int three[3] = { p[0][1], p[1][1], p[2][1] };
    sendn(sv[0], "t", 1, three, 3);
    r = recvn(sv[1], b, 1, fds, 0, &n, &fl); OK(r == 1 && n == 0 && (fl & MSG_CTRUNC), "lost ones are told of");

    /* read() passes over a message: its descriptor is gone, the next message has its own */
    sendn(sv[0], "x", 1, &p[0][1], 1); sendn(sv[0], "y", 1, &p[1][1], 1);
    r = (int)read(sv[1], b, 100); OK(r == 1 && b[0] == 'x', "read() stops there too");
    r = recvn(sv[1], b, 100, fds, 4, &n, &fl); OK(r == 1 && b[0] == 'y' && n == 1 && same(fds[0], p[1][0]), "after a read()"); if (n) close(fds[0]);

    /* queued descriptors do not outlive the socket: the pipe's other end sees that nobody has it any more */
    int q[2];
    if (pipe(q)) fails++;
    sendn(sv[0], "z", 1, &q[1], 1); close(q[1]);
    struct pollfd pf = { q[0], POLLIN, 0 };
    OK(poll(&pf, 1, 50) == 0, "kept while on its way");
    close(sv[1]);
    OK(poll(&pf, 1, 2000) == 1 && read(q[0], b, 1) == 0, "end of file when the receiver is gone");
    close(q[0]); close(sv[0]);

    /* two threads send on one socket: every descriptor is that of the bytes it came with */
    if (ends(named, sv)) { fails++; return; }
    pthread_t t[2];
    for (int i = 0; i < 2; i++) pthread_create(&t[i], 0, sender, &sv[0]);
    int wrong = 0;
    for (int i = 0; i < 600; i++) {
        char d[8] = { 1 };
        r = recvn(sv[1], b, 8, fds, 1, &n, &fl);
        if (r != 8 || n != 1) { wrong++; if (r <= 0) break; continue; }
        if (read(fds[0], d, 8) != 8 || memcmp(d, b, 8)) wrong++;
        close(fds[0]);
    }
    for (int i = 0; i < 2; i++) pthread_join(t[i], 0);
    OK(!wrong, "two senders");
    close(sv[0]); close(sv[1]);
    for (int i = 0; i < 3; i++) { close(p[i][0]); close(p[i][1]); }
}

int main(void)
{
    for (int i = 0; i < 3; i++) { run(0); run(1); }
    if (fails) printf("scmorder: %d FAILED\n", fails); else printf("scmorder: all passed\n");
    return fails != 0;
}
