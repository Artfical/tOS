# tOS starts from its disk without the disc, deleted files give their space back, and faster Linux windows

## disks | Added
- An installed disk starts tOS by itself. When the installer is done, take the disc out and restart. This works on IDE, SATA and NVMe disks, on computers that start with a BIOS.
- A disk installed by an earlier version gets this too, with everything on it kept: after this update, log in and leave the computer on for a few minutes. Then the disc can go.
- An update takes over the start of the disk only after it has reached the login window once. One that does not start leaves the disk as it was.

## disks | Fixed
- On an installed system deleting a file never gave its space back, so the disk only got fuller. It does now. The first start after this update looks through the disk once and frees what files deleted earlier had left.
- Empty folders on the startup disk can be removed.
- `mkdir name` and `mv` in the Terminal work in the folder you are in. `mkdir` said nothing and made the folder somewhere else, in memory.
- A slow disk no longer loses data: the IDE driver gave up on a disk that was busy for some seconds, and the file system went on as if the block had been read or written. It waits up to 30 seconds now, and an error stops the write and is reported.
- A disk that gets full in the middle of a file leaves the file as long as what was written.

## apps | Improved
- Linux programs in a window (Firefox, LibreOffice, VLC, Geany, Wine) give their pictures to the screen through shared memory: in a test 6 times as many a second. This comes with version 1.19.7-12 of the `xorg` package.

## disks | Improved
- Older builds that nothing starts any more are removed from the disk: about 22 MB each.
