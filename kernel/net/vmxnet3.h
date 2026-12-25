#ifndef VMXNET3_H
#define VMXNET3_H

#include <stdint.h>

/* VMware's paravirtual network card (15AD:07B0) */
int  vmxnet3_init(void);
void vmxnet3_send(void *data, int len);
int  vmxnet3_poll(uint8_t *buf, int max_len);

#endif
