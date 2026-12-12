# The Calculator can be read, and Firefox keeps site data

## desktop | Fixed
- The Calculator shows its digits and its result in white: they were dark grey on its dark display when the light theme was on, and could not be read.
- Firefox's site storage (IndexedDB) works: Linux programs can now ask how much room a file system has left (`statfs` and `fstatfs`), which Firefox's storage code needs before it opens a database.
- The `alsa-lib` plugin that lets Firefox play through the sound card loads again (it was built in a way that needed a symbol the library does not have). Firefox's sound still starts late or not at all on some runs; see Drivers in the docs.
