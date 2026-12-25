#ifndef ES1370_H
#define ES1370_H

/* Ensoniq AudioPCI: ES1371/ES1373 (what VMware gives many machines) and ES1370 (QEMU). Playing only, through its second converter.
 * Gives the card to pcmring; 0 = found */
int es1370_init(void);

#endif
