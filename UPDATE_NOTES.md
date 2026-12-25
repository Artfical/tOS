# IDE disks are several times as fast

## disks | Improved
- IDE disks (the usual ones in many virtual machines) carry their data into memory themselves (DMA) instead of having the processor move every word. The last step of an installation took 56 seconds instead of 383 in a test. If a disk makes a mistake this way, tOS goes back to the old way for it and writes the data again.

## disks | Fixed
- The number of free blocks on the startup disk could be off by one after the computer was switched off.

## apps | Improved
- 64-bit programs can run 32-bit code, with a thread segment for each thread. This is what the coming version of the `wine` package needs for 32-bit Windows programs.
- More than 16 threads of 32-bit programs can run at once.
