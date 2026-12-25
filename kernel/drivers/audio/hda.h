#ifndef HDA_H
#define HDA_H

/* Intel High Definition Audio (PCI class 04:03): most PCs since 2005, VMware, VirtualBox and QEMU's intel-hda. Playing only.
 * Looks for a controller with an analog output and gives it to pcmring; 0 = found */
int hda_init(void);

#endif
