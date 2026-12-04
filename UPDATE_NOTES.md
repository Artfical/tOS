# Sound, and Firefox stays open

## terminal | New
- Sound for programs: `/dev/dsp` plays 16-bit stereo 48000 Hz through an AC97 sound card (QEMU `-device AC97`, VirtualBox's default). The `alsa-lib` package (1.2.12-2) has a plugin that makes ALSA's default device play through it, so programs that use libasound have sound. Sound cards other than AC97 (Intel HDA, most PCs) have no driver yet.
- Firefox's own sound follows with its next build (cubeb, Mozilla's audio library, refuses ALSA because of a bug that the Firefox build now patches).

## firefox | Fixed
- Firefox no longer closes itself after a few pages: every shared memory a program made (Firefox makes thousands) stayed in the kernel for good; they are given back now when nobody has them open or mapped any more. mozilla.org, Wikipedia and a search engine open one after the other.
- Firefox's icon in the Dock and the store is the one of its own build.

## appstore | Fixed
- Every app of the store has an icon of its own (Wine, GCC, Python, Node.js, Git and Vim); apps.artfical.com has them too, and its screenshots are the new ones.

## terminal | Fixed
- Programs can map many more shared files at once (the table held 96).

## terminal | Developers
- Documentation: Sound for programs. `tools/alsa-tos/pcm_tos.c` is the ALSA plugin.
