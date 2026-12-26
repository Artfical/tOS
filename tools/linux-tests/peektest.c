/* MSG_PEEK and FIONREAD on TCP and UDP sockets over the loopback: what is looked at stays there, whole; the end of the stream is 0 and "nothing yet" EAGAIN */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
static int bad;
static void check(int ok, const char *what) { if (!ok) { printf("peektest: FAIL %s (errno %d)\n", what, errno); bad++; } }
static int ready(int fd) { struct pollfd p = { fd, POLLIN, 0 }; return poll(&p, 1, 5000) == 1 && (p.revents & POLLIN); }
int main(void)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) }, from; socklen_t n = sizeof a; char b[100]; int k = 0;
    int l = socket(AF_INET, SOCK_STREAM, 0), c = socket(AF_INET, SOCK_STREAM, 0);
    check(!bind(l, (void *)&a, sizeof a) && !listen(l, 2) && !getsockname(l, (void *)&a, &n) && !connect(c, (void *)&a, sizeof a), "a connection");
    int s = accept(l, 0, 0); check(s >= 0, "accept");
    check(recv(c, b, 1, MSG_PEEK | MSG_DONTWAIT) == -1 && errno == EAGAIN, "nothing yet");
    check(write(s, "hello tOS", 9) == 9 && ready(c), "data comes");
    memset(b, 0, sizeof b); check(recv(c, b, 1, MSG_PEEK) == 1 && b[0] == 'h', "one byte");
    memset(b, 0, sizeof b); check(recv(c, b, 99, MSG_PEEK) == 9 && !memcmp(b, "hello tOS", 9) && !ioctl(c, FIONREAD, &k) && k == 9, "all of it");
    memset(b, 0, sizeof b); check(read(c, b, 6) == 6 && recv(c, b, 99, MSG_PEEK) == 3 && !memcmp(b, "tOS", 3) && read(c, b, 99) == 3 && !memcmp(b, "tOS", 3), "it was still there");
    close(s); check(ready(c) && recv(c, b, 1, MSG_PEEK) == 0 && read(c, b, 1) == 0, "the end"); close(c); close(l);
    int u = socket(AF_INET, SOCK_DGRAM, 0), v = socket(AF_INET, SOCK_DGRAM, 0); a.sin_port = 0; n = sizeof a;
    check(!bind(u, (void *)&a, sizeof a) && !getsockname(u, (void *)&a, &n) && sendto(v, "packet", 6, 0, (void *)&a, sizeof a) == 6 && ready(u), "a datagram");
    n = sizeof from; memset(b, 0, sizeof b); check(recvfrom(u, b, 99, MSG_PEEK, (void *)&from, &n) == 6 && !memcmp(b, "packet", 6) && from.sin_addr.s_addr == a.sin_addr.s_addr, "looked at");
    memset(b, 0, sizeof b); check(recv(u, b, 3, MSG_PEEK) == 3 && recv(u, b, 99, MSG_DONTWAIT) == 6 && !memcmp(b, "packet", 6) && recv(u, b, 99, MSG_DONTWAIT) == -1, "then taken, once");
    struct sockaddr_in w = { .sin_family = AF_INET }; n = sizeof w; int x = socket(AF_INET, SOCK_DGRAM, 0); check(!bind(x, (void *)&w, sizeof w) && !getsockname(x, (void *)&w, &n) && !w.sin_addr.s_addr && w.sin_port, "bound to any address");
    x = socket(AF_INET, SOCK_STREAM, 0); w.sin_addr.s_addr = htonl(0x08080808); w.sin_port = 0; check(bind(x, (void *)&w, sizeof w) == -1 && errno == EADDRNOTAVAIL, "an address of another machine");
    for (int i = 0; i < 20; i++) { b[0] = (char)i; sendto(v, b, 1 + i, 0, (void *)&a, sizeof a); }
    int got = 0; for (int i = 0; i < 20 && ready(u); i++) { int r = recv(u, b, 99, 0); if (r == 1 + i && b[0] == i) got++; else break; } check(got == 20, "20 datagrams, in order"); if (got != 20) printf("  %d came\n", got);
    printf(bad ? "peektest: %d FAILED\n" : "peektest: all passed\n", bad); return bad != 0;
}
