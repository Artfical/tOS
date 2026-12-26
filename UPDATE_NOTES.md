# Symbolic links on the startup disk, and libraries are loaded once

## disks | Added
- Symbolic links on an installed system's disk. Until now a program that made one in your home folder got an error; Wine needs more than 1600 of them. A link may lead to another disk or to memory and back.
- Files on the startup disk keep the time they were changed.

## disks | Improved
- Reading from the startup disk is faster: neighbouring blocks are read at once, and what is asked for again and again is kept in memory. Mapping a file of 24 MB took 55 seconds in a test and takes less than one now.

## disks | Fixed
- `rm -r` and other programs that remove files while they read a folder passed over some of them in big folders.
- `..` after a link to a folder leads to the parent of the folder that is really there, as on Linux.

## apps | Improved
- The code of programs and libraries is in memory once, however many programs use it. When memory gets short, what no program uses is let go.
