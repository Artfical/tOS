# tOS starts on UEFI computers

## startup | Added
- The disc and a USB stick made from it start with UEFI as well as with a BIOS. Secure Boot has to be off.
- An installed disk starts by itself with UEFI too. The same disk works with both. A disk installed by an earlier version gets this after the update: log in and leave the computer on for a few minutes.
- Shut Down turns the computer off. Until now it only showed that it was safe to do so by hand.

## startup | Fixed
- tOS uses all of the memory on computers whose firmware keeps parts of it for itself.
- tOS starts about 5 seconds sooner: a test of the clock that was meant to be temporary ran at every start.
- The clock that times animations and waiting is exact on every start. On a busy virtual machine it could be off.
- `sleep` in the Terminal waits as long as it is told. It was over too soon.
