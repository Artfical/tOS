# git commit works

## desktop | Fixed
- `git commit` no longer ends with `fatal: mmap failed: Bad file descriptor`. A program that closes standard output and opens a file (Git does) is given descriptor 1 for it, as on Linux; mapping that file into memory was refused because descriptors 0 to 2 were never looked up. They now stand for the file they were redirected to.
