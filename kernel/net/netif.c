#include "netif.h"
#include "net.h"
#include "string.h"

/*
 * What a Linux program may ask about the network interfaces: the rtnetlink dumps (getifaddrs, if_nameindex, `ip`) and the SIOCGIF* calls.
 * There are two, "lo" and the network card "eth0", the card up while it has an address. Only their IPv4 addresses are told: programs have no IPv6
 * sockets here, and glibc's name lookups leave IPv6 out when no interface has an address of that kind.
 */

#define NIFS 2
#define IFF_CARD (0x1u | 0x2u | 0x40u | 0x1000u)       /* UP, BROADCAST, RUNNING, MULTICAST */
#define IFF_LO   (0x1u | 0x8u | 0x40u)                 /* UP, LOOPBACK, RUNNING */

typedef struct { const char *name; uint32_t flags, mtu, ip, mask; uint16_t type; const uint8_t *mac; } netif_t;

static netif_t netif(int index)
{
    static const uint8_t none[6];
    netif_t n;
    if (index == 1) { n.name = "lo"; n.flags = IFF_LO; n.mtu = 65536; n.ip = IP4(127, 0, 0, 1); n.mask = IP4(255, 0, 0, 0); n.type = 772; n.mac = none; }
    else { n.name = "eth0"; n.flags = net_ip ? IFF_CARD : 0x1002u; n.mtu = 1500; n.ip = net_ip; n.mask = net_netmask; n.type = 1; n.mac = net_mac; }
    return n;
}

static uint8_t prefix_of(uint32_t mask)
{
    uint8_t n = 0;
    for (int i = 0; i < 32; i++) n = (uint8_t)(n + (mask >> i & 1));
    return n;
}

typedef struct { uint8_t *out; uint32_t len, cap, msg, seq, pid; } nl_t;

static void put(nl_t *n, const void *data, uint32_t len)
{
    if (n->len + len <= n->cap) { if (data) memcpy(n->out + n->len, data, len); else memset(n->out + n->len, 0, len); }
    n->len += len;
}

static void begin(nl_t *n, uint16_t type, uint16_t flags)
{
    n->msg = n->len;
    uint32_t h[4] = { 0, (uint32_t)type | (uint32_t)flags << 16, n->seq, n->pid };
    put(n, h, 16);
}

static void end(nl_t *n)
{
    uint32_t l = n->len - n->msg;
    if (n->len <= n->cap) memcpy(n->out + n->msg, &l, 4);
    if (n->len & 3) put(n, 0, 4 - (n->len & 3));
}

static void attr(nl_t *n, uint16_t type, const void *data, uint16_t len)
{
    uint16_t h[2] = { (uint16_t)(len + 4), type };
    put(n, h, 4);
    put(n, data, len);
    if (len & 3) put(n, 0, 4 - (len & 3u));
}

static void link_msg(nl_t *n, int i, uint16_t flags)
{
    netif_t f = netif(i);
    static const uint8_t all[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF }, none[6];
    begin(n, 16, flags);                                    /* RTM_NEWLINK */
    uint32_t b[4] = { (uint32_t)f.type << 16, (uint32_t)i, f.flags, 0 };
    put(n, b, 16);
    uint8_t up = f.flags & 0x40 ? 6 : 2;
    uint32_t q = 1000;
    attr(n, 3, f.name, (uint16_t)(strlen(f.name) + 1));
    attr(n, 13, &q, 4);
    attr(n, 16, &up, 1);
    attr(n, 4, &f.mtu, 4);
    attr(n, 1, f.mac, 6);
    attr(n, 2, i == 1 ? none : all, 6);
    end(n);
}

static void addr_msg(nl_t *n, int i, uint16_t flags)
{
    netif_t f = netif(i);
    if (!f.ip) return;
    begin(n, 20, flags);                                    /* RTM_NEWADDR */
    uint8_t b[8] = { 2, prefix_of(f.mask), 0x80, (uint8_t)(i == 1 ? 254 : 0), (uint8_t)i, 0, 0, 0 };
    put(n, b, 8);
    uint32_t bc = f.ip | ~f.mask;
    attr(n, 1, &f.ip, 4);
    attr(n, 2, &f.ip, 4);
    if (i != 1) attr(n, 4, &bc, 4);
    attr(n, 3, f.name, (uint16_t)(strlen(f.name) + 1));
    end(n);
}

static void route_msg(nl_t *n, int def, uint16_t flags)
{
    uint32_t dev = 2, net = net_ip & net_netmask;
    begin(n, 24, flags);                                    /* RTM_NEWROUTE */
    uint8_t b[12] = { 2, (uint8_t)(def ? 0 : prefix_of(net_netmask)), 0, 0, 254, 2, (uint8_t)(def ? 0 : 253), 1, 0, 0, 0, 0 };
    put(n, b, 12);
    if (def) attr(n, 5, &net_gateway, 4);
    else { attr(n, 1, &net, 4); attr(n, 7, &net_ip, 4); }
    attr(n, 4, &dev, 4);
    end(n);
}

int netlink_answer(const uint8_t *req, uint32_t len, uint32_t pid, uint8_t *out, uint32_t cap)
{
    nl_t n = { out, 0, cap, 0, 0, pid };
    while (len >= 16) {
        uint32_t ml, seq;
        uint16_t type, flags;
        memcpy(&ml, req, 4); memcpy(&type, req + 4, 2); memcpy(&flags, req + 6, 2); memcpy(&seq, req + 8, 4);
        if (ml < 16 || ml > len) break;
        n.seq = seq;
        int dump = (flags & 0x300) != 0, err = 0;
        uint8_t family = ml > 16 ? req[16] : 0;
        uint16_t multi = dump ? 2 : 0;
        if (type == 18 && dump) for (int i = 1; i <= NIFS; i++) link_msg(&n, i, multi);
        else if (type == 18) {                               /* one link, by its number or its name */
            uint32_t want = 0;
            if (ml >= 32) memcpy(&want, req + 20, 4);
            for (uint32_t o = 32; !want && o + 4 <= ml;) {
                uint16_t al, at;
                memcpy(&al, req + o, 2); memcpy(&at, req + o + 2, 2);
                if (al < 4 || o + al > ml) break;
                if (at == 3) for (int i = 1; i <= NIFS; i++) { netif_t f = netif(i); uint32_t l = (uint32_t)strlen(f.name); if (al - 4u >= l && !memcmp(req + o + 4, f.name, l) && (al - 4u == l || !req[o + 4 + l])) want = (uint32_t)i; }
                o += (al + 3u) & ~3u;
            }
            if (want >= 1 && want <= NIFS) link_msg(&n, (int)want, 0); else err = 19;               /* ENODEV */
        }
        else if (type == 22 && dump) { if (family == 0 || family == 2) for (int i = 1; i <= NIFS; i++) addr_msg(&n, i, multi); }
        else if (type == 26 && dump) { if ((family == 0 || family == 2) && net_ip) { if (net_gateway) route_msg(&n, 1, multi); route_msg(&n, 0, multi); } }
        else if (type >= 16) err = 95;                       /* EOPNOTSUPP: nothing can be changed this way */
        if (err || (!dump && (flags & 4))) {                 /* NLMSG_ERROR (0 is the acknowledgement asked for) */
            int32_t e = -err;
            begin(&n, 2, 0); put(&n, &e, 4); put(&n, req, 16); end(&n);
        } else if (dump) { int32_t z = 0; begin(&n, 3, 2); put(&n, &z, 4); end(&n); }                  /* NLMSG_DONE */
        ml = (ml + 3) & ~3u;
        if (ml >= len) break;
        req += ml; len -= ml;
    }
    return n.len <= cap ? (int)n.len : -1;
}

/* SIOCGIF*: ifr is the program's struct ifreq (the name, then what is asked) in kernel memory; 0, or a negative error */
int netif_ioctl(uint32_t req, uint8_t *ifr)
{
    int found = 0;
    if (req == 0x8910) { int32_t i; memcpy(&i, ifr + 16, 4); if (i >= 1 && i <= NIFS) found = i; }     /* SIOCGIFNAME: by its number */
    else for (int i = 1; i <= NIFS; i++) if (!strncmp((char *)ifr, netif(i).name, 16)) found = i;
    if (!found) return -19;                                  /* ENODEV */
    netif_t f = netif(found);
    uint8_t *v = ifr + 16;
    uint32_t a = 0;
    switch (req) {
    case 0x8910: memset(ifr, 0, 16); strcpy((char *)ifr, f.name); return 0;
    case 0x8913: { uint16_t fl = (uint16_t)f.flags; memcpy(v, &fl, 2); return 0; }                     /* SIOCGIFFLAGS */
    case 0x8921: memcpy(v, &f.mtu, 4); return 0;                                                       /* SIOCGIFMTU */
    case 0x8927: memset(v, 0, 16); memcpy(v, &f.type, 2); memcpy(v + 2, f.mac, 6); return 0;           /* SIOCGIFHWADDR */
    case 0x8933: memcpy(v, &found, 4); return 0;                                                       /* SIOCGIFINDEX */
    case 0x8942: { uint32_t q = 1000; memcpy(v, &q, 4); return 0; }                                    /* SIOCGIFTXQLEN */
    case 0x8915: a = f.ip; break;                                                                      /* SIOCGIFADDR */
    case 0x8919: a = found == 1 ? 0 : f.ip | ~f.mask; break;                                           /* SIOCGIFBRDADDR */
    case 0x891b: a = f.mask; break;                                                                    /* SIOCGIFNETMASK */
    default: return -25;                                                                               /* ENOTTY */
    }
    if (!f.ip) return -99;                                   /* EADDRNOTAVAIL */
    memset(v, 0, 16);
    v[0] = 2;
    memcpy(v + 4, &a, 4);
    return 0;
}

/* SIOCGIFCONF: the i-th interface that has an address, as a struct ifreq of `size` bytes; 0 = no more */
int netif_conf(int i, uint8_t *ifr, uint32_t size)
{
    for (int k = 1; k <= NIFS; k++) {
        netif_t f = netif(k);
        if (!f.ip || i--) continue;
        memset(ifr, 0, size);
        strcpy((char *)ifr, f.name);
        ifr[16] = 2;
        memcpy(ifr + 20, &f.ip, 4);
        return 1;
    }
    return 0;
}
