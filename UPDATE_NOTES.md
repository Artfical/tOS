# Sound on most computers, and tOS installs on VMware's disks

## sound | Added
- HD Audio sound cards: most PCs since 2005, VMware and VirtualBox.
- The Ensoniq AudioPCI, the other sound card VMware gives its machines. It was tried with QEMU's ES1370; the ES1371 in VMware is set up differently, and that part could not be tried here.

## sound | Fixed
- Sound on AC97 cards (VirtualBox's usual one) crackled: small gaps, many a second. It is even now.
- Opening the media player no longer resets the card while something else plays.

## disks | Added
- SCSI disks on the controllers VMware offers: LSI Logic, LSI Logic SAS and Paravirtual. The disk was not seen before. tOS installs on them and starts from them without the disc. This was tried with the SAS and the Paravirtual one; the parallel LSI Logic speaks the same language as the SAS one, but there was none here to try it with.

## network | Added
- The network cards E1000e (82574L) and vmxnet3, which VMware gives newer machines.
