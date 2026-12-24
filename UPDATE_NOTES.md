# Firefox keeps its bookmarks and stays up, the terminal shows whole-screen programs, and safer files

## kernel | Fixed
- After a while the system could run out of memory with hundreds of megabytes free: pages were handed out just above the kernel's own heap, which then could not grow. Firefox lost its bookmarks and history ("one of the files is in use"), showed "disk I/O error" and closed. The highest free page is taken now.
- Memory a program gives back (`madvise` with `MADV_DONTNEED` or `MADV_FREE`) is free again. It was only filled with zeros, so Firefox used more and more; and memory shared with other programs is left alone.
- Two tasks that opened files at the same moment could get each other's path. An installation stopped with "could not write", now and then, and a file could be written in another's place.
- `pread`, `pwrite` and the size of an open file no longer move the place other users of the file are reading at, and a file opened to append is always written at its end.
- The file systems on disks do one thing at a time.
- A program started in the background may use descriptor 3 for itself (Firefox could not start its helper processes when its output went to a file).

## terminal | Fixed
- Programs are told what the Terminal can do (`TERM=xterm-256color`; it was `dumb`). nano, vim, htop, git and others draw their screens and colours.
- tmux runs: a program may write to the terminal through the descriptor it reads from, and `poll` looks at the terminal itself.

## packages | Fixed
- Packages with file names longer than 100 characters are unpacked. Wine could never be installed from the App Store; `wine` 10.0-3 is on the server, for older versions of tOS too.

## tools | Added
- `tools/store-test.py` gets every app of the App Store on a fresh system, opens it and removes it.
