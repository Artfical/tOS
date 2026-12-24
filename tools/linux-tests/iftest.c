/* The network interfaces as programs ask for them: if_nameindex and getifaddrs (rtnetlink), SIOCGIF*, and who is at the other end of a socket */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int fails;
#define OK(c, what) do { if (!(c)) { printf("iftest: FAIL %s (errno %d)\n", what, errno); fails++; } } while (0)

int main(void)
{
    struct if_nameindex *ni = if_nameindex();
    int n = 0, lo = 0;
    for (; ni && ni[n].if_index; n++) { printf("iftest: %u %s\n", ni[n].if_index, ni[n].if_name); if (!strcmp(ni[n].if_name, "lo")) lo = (int)ni[n].if_index; }
    OK(n >= 1 && lo, "if_nameindex");
    char name[IF_NAMESIZE] = "";
    OK(if_nametoindex("lo") == (unsigned)lo && if_indextoname((unsigned)lo, name) && !strcmp(name, "lo"), "a name and its number");
    OK(if_nametoindex("nosuch0") == 0, "a name that is not there");
    struct ifaddrs *a = 0;
    int home = 0;
    OK(getifaddrs(&a) == 0, "getifaddrs");
    for (struct ifaddrs *i = a; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        char ip[32], mask[32];
        inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, ip, 32);
        inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_netmask)->sin_addr, mask, 32);
        printf("iftest: %s %s mask %s flags %x\n", i->ifa_name, ip, mask, i->ifa_flags);
        if (!strcmp(ip, "127.0.0.1") && !strcmp(mask, "255.0.0.0") && (i->ifa_flags & IFF_LOOPBACK)) home = 1;
    }
    OK(home, "127.0.0.1 is on lo");
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq r[8];
    struct ifconf c = { sizeof(r), { (void *)r } };
    OK(ioctl(s, SIOCGIFCONF, &c) == 0 && c.ifc_len >= (int)sizeof(r[0]) && c.ifc_len % (int)sizeof(r[0]) == 0, "SIOCGIFCONF");
    struct ifreq q;
    memset(&q, 0, sizeof(q));
    strcpy(q.ifr_name, "lo");
    OK(ioctl(s, SIOCGIFADDR, &q) == 0 && ((struct sockaddr_in *)&q.ifr_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK), "SIOCGIFADDR");
    OK(ioctl(s, SIOCGIFFLAGS, &q) == 0 && (q.ifr_flags & IFF_UP), "SIOCGIFFLAGS");
    strcpy(q.ifr_name, "nosuch0");
    OK(ioctl(s, SIOCGIFFLAGS, &q) < 0 && errno == ENODEV, "SIOCGIFFLAGS of none");
    int sv[2];
    struct ucred u;
    socklen_t l = sizeof(u);
    OK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0 && getsockopt(sv[0], SOL_SOCKET, SO_PEERCRED, &u, &l) == 0 && u.pid == getpid() && u.uid == getuid() && u.gid == getgid(), "SO_PEERCRED");
    if (fails) printf("iftest: %d FAILED\n", fails); else printf("iftest: all passed\n");
    return fails != 0;
}
