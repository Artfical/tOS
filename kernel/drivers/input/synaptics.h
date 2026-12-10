/* Synaptics PS/2 touchpad interface. The protocol follows Linux's psmouse
 * Synaptics driver (GPL-2.0-only; see LICENSE-GPL-2.0 next to synaptics.c).
 * SPDX-License-Identifier: GPL-2.0-only */
#ifndef TOS_SYNAPTICS_H
#define TOS_SYNAPTICS_H

#include <stdint.h>

int synaptics_detect(void);
int synaptics_init(void);
void synaptics_shutdown(void);

/* Absolute mode (the touchpad reports where the finger is, in its own units):
 * synaptics_try_absolute() queries the pad and switches it over; 1 = absolute packets
 * from now on, 0 = stay with standard relative packets. */
typedef struct {
    int x, y;        /* 0..1000 across the pad (y already inverted: 0 at the top edge) */
    int contact;     /* a finger is down */
    int fingers;     /* how many (0 when none; 2 and 3 only on multifinger pads) */
    int left, right; /* the buttons (a clickpad's press counts as left) */
} syn_abs_t;

int synaptics_try_absolute(void);
int synaptics_abs_active(void);
int synaptics_abs_byte_ok(int idx, uint8_t b);                 /* sync bits of byte idx of a packet */
int synaptics_abs_decode(const uint8_t buf[6], syn_abs_t *out); /* 1 = a packet, filled */

#endif
