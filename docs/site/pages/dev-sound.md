title: Sound for programs
lede: Programs can play sound on tOS through /dev/dsp (OSS style) or through ALSA (libasound, which is what Firefox uses). This page says what is there, what card it needs and how to try it.
icon: media
---
## What you need

tOS plays sound through an **Intel AC97** sound card: QEMU with `-device AC97`, VirtualBox (its default sound card is AC97) or VMware set to AC97. There is no driver for Intel HDA cards (most PCs) or for the Ensoniq ES1371 yet: without an AC97 card, `/dev/dsp` is not there and programs have no sound.

## /dev/dsp

Open `/dev/dsp` for writing and write 16-bit little-endian stereo frames at 48000 Hz. A write waits until the card has room, so a program that writes as fast as it can plays at the right speed. The usual OSS calls (`SNDCTL_DSP_SETFMT`, `SPEED`, `CHANNELS`, `STEREO`, `SYNC`, `GETOSPACE`) are accepted and always answer with that format.

## ALSA

tOS has no ALSA kernel devices. The `alsa-lib` package has the library (`libasound.so.2`), its configuration, and a plugin (`libasound_module_pcm_tos.so`) that makes the **default** PCM play through `/dev/dsp`. It takes mono or stereo, 8000 to 192000 Hz and 8-bit, 16-bit, 32-bit and float samples and gives the card 16-bit stereo 48000 Hz. A program that opens `"default"` just works:

```
#include <alsa/asoundlib.h>
snd_pcm_t *pcm;
snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0);
snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2, 44100, 1, 200000);
snd_pcm_writei(pcm, frames, count);
```

Compile it with `gcc play.c -o play -lasound` after `sudo tpkg install alsa-lib gcc`. Set `TOS_ALSA_DEBUG=1` to have the plugin say what it does.

## Firefox

Firefox plays through ALSA with that plugin. Its build has to be patched for one bug in cubeb, Mozilla's audio library: its ALSA backend asks how many channels the device has with a structure it never filled in (see `.github/workflows/firefox.yml`, step Patches).

The plugin works and the card plays what it is given, but Firefox's own sound is not reliable yet: the page's audio stream sometimes starts late (about 15 seconds after the click) and sometimes not at all, with the same page and the same build. The plugin writes a short log to `/tmp/alsa-tos.log` (when it opens, the first transfers, then one line in two thousand): sound that is all zeros there means Firefox itself is giving no sound. The Firefox package sets `media.cubeb.sandbox` to false, so the sound runs in the page's own process (the separate audio server could not create the stream at all).

## What is not there

- Recording (the microphone): no capture.
- Several programs playing at once: the card takes one stream; the last to write wins.
- Intel HDA and other sound cards.
