#ifndef NETIF_H
#define NETIF_H

#include <stdint.h>

/* the network interfaces as Linux programs ask about them (rtnetlink, SIOCGIF*) */
int netlink_answer(const uint8_t *req, uint32_t len, uint32_t pid, uint8_t *out, uint32_t cap);     /* the messages that answer it: how many bytes, -1 = no room */
int netif_ioctl(uint32_t req, uint8_t *ifr);
int netif_conf(int i, uint8_t *ifr, uint32_t size);

#endif
