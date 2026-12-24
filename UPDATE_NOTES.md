# Windows programs run, tOS installs on SATA and NVMe disks, and all of the memory is used

## kernel | Added
- Memory above 4 GB is used, up to 64 GB. Until now tOS saw at most 3 GB, whatever the computer had. Programs get it first. (The boot disc tells tOS where that memory is: with a disc from before this version, download the new one.)

## kernel | Improved
- The kernel's memory allocator is new. It looked through every block it had for each request, with interrupts off, and never joined blocks that were given back, so the system got slower and larger the longer it ran. Finding room now takes the same few steps however much is in use, and what is free goes back to the system.
- Threads that open files at the same moment no longer get the same descriptor, and programs that connect to a server at once all reach it.
- A write to a pipe or a local socket takes all of the data, as on Linux, also when it is more than fits at once.
- More at once: 64 programs (40 before), 512 pipes, 256 sockets, and 512 descriptors watched with `epoll` in each program (32 before).

## network | Added
- Programs can ask which network interfaces there are and what addresses they have (`getifaddrs`, `if_nameindex`, `SIOCGIFCONF` and the like).

## disks | Fixed
- SATA disks can be used. Their size was never asked, so nothing could be read from them.
- NVMe disks are read and written correctly. An answer that took longer than some milliseconds was taken for the next command's.
- tOS installs on SATA and NVMe disks, not only on IDE ones. VMware and VirtualBox often give a virtual machine such a disk.
- Data is written to ext4 disks six times as fast: it goes to its place directly, and the journal keeps the file system's own records.

## apps | Fixed
- Wine runs Windows programs, in the Terminal and in windows. Descriptors sent over a socket stay with the message they came with; two messages in a row were handed over as one, and Wine's server let the program go. The `wine` package is 50 MB instead of 74.
- htop lists the programs, with their real memory, processor time, threads and owner; ps and top show these too.
