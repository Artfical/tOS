# Filesystem driver test harness

`fs_host.c` compiles one kernel filesystem driver unchanged into a hosted program (with
ASan/UBSan) and runs it against an image file.

    ./build.sh ext4 1            # FS and NAMEMODE (0 Unicode ci, 1 bytes cs, 2 8.3 ci, 3 ASCII ci)
    /tmp/fs_host_ext4 IMG fuzz SEED 300                    # random ops checked against an in-memory model
    /tmp/fs_host_ext4 IMG script mkdir:d create:d/f:50 ls:d cat:d/f rm:d/f mv:a:b

Check the result with the filesystem's own fsck (`e2fsck -fn`, `fsck.vfat -n`,
`fsck.exfat -n`) on the image afterwards.

`cmptree.py HARNESS IMG SRCDIR` reads every file of SRCDIR through the driver (script `hash:`
command, FNV-1a 64) and reports any difference; use it on images made with
`mkfs.btrfs -r`, `mkfs.ext4 -d` or a loop mount to check read support byte for byte.

## tFS

`tfsk_fuzz.c` does the same for tFS (`kernel/fs/tfsk.c`): random operations against a model, and `list` to compare what is on the image afterwards.
`tfsk_check.py IMG` then looks at the image without any of the driver's code: every block and inode in use has one owner and is marked, nothing else is.
`tfsk_fuzz IMG fault SEED OPS` does it while one read or write in 150 fails (then `tfsk_check.py IMG --faults`).
Built with `-DOLD` and the driver from before 0.9.184, it makes volumes of version 1, which the present driver has to change to version 2 with every file as
it was; `tfsk_check.py IMG --share N` first gives N blocks to two files each, the damage two programs writing at once could do before 0.9.182.
