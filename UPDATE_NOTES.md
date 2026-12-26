# Windows programs: 32-bit ones, sound and installers on an installed system

## apps | Added
- What the new `wine` package (10.0-5) needs. It runs 32-bit Windows programs as well as 64-bit ones, plays their sound, and installs `.msi` packages. Get it with `sudo tpkg install wine`.

## disks | Added
- Symbolic links on an installed system's disk. Until now a program that made one in your home folder got an error; Wine needs more than 1600 of them. A link may lead to another disk or to memory and back.
- Files on the startup disk can be made shorter or longer (`ftruncate`), and keep the time they were changed.

## disks | Improved
- Reading from the startup disk is faster: neighbouring blocks are read at once, and what is asked for again and again is kept in memory. Mapping a file of 24 MB took 55 seconds in a test and takes less than one now.

## disks | Fixed
- On the startup disk, what a program wrote behind the end of a file landed at the end instead, in the wrong place.
- `rm -r` and other programs that remove files while they read a folder passed over some of them in big folders.
- `..` after a link to a folder leads to the parent of the folder that is really there, as on Linux.

## network | Fixed
- A program that listens on `127.0.0.1` could be reached from the network. It is for this computer only now, and packets from the network that claim to be from `127.x` are dropped.
- A program that looks at data without taking it (`MSG_PEEK`) was told that the connection had ended.
- UDP keeps the packets that arrive together. Only the first was kept, so answers to two questions asked at once could get lost.

## sound | Improved
- Sound does not stop and start any more when a program is a little late with the next piece, and programs can ask how much is still to be played.

## apps | Improved
- The code of programs and libraries is in memory once, however many programs use it. When memory gets short, what no program uses is let go.
