# Linux build (CLI)

`namtoclo` builds and runs on Linux (Ubuntu and Kubuntu 26.04, GCC 15, December 2026). This
covers conversion, output-level normalization, MIDI device listing, and the GP-5/GP-50 upload,
slot list and delete commands. Conversion and upload over the ALSA sequencer have been
confirmed on a real GP-5: a converted file uploaded from Kubuntu and played as expected. GP-50
and GP-200 have not been tried on Linux. There is no GUI, and the `tone3000` commands are not
available (they need a Linux network back end).

## Build

Packages (Ubuntu/Kubuntu):

```bash
sudo apt install build-essential cmake git libasound2-dev
```

Configure needs network access: CMake fetches NeuralAmpModelerCore, r8brain and SoXR.

```bash
cmake --preset linux
cmake --build --preset linux -j"$(nproc)"
ctest --test-dir build-linux            # hardware-free protocol test
```

The executable is `build-linux/namtoclo`; `nam_input_wav.wav` and `reference_clips/` are copied next
to it. To make a self-contained folder you can copy to another machine with the same distribution
(it needs only `libasound2` and the standard C/C++ runtime at run time):

```bash
cmake --install build-linux --prefix ~/opt/namtoclo
```

## Use

```bash
namtoclo convert amp.nam --output out/                      # writes ..._GP200_1024.clo and ..._GP5GP50_512.clo
namtoclo convert amp.nam --output out/ --level-target -18   # ... and normalize their output level
namtoclo level out/*.clo                                    # report the output level of existing CLOs
namtoclo level old.clo --level-target -18 --output leveled/ # re-level existing files (writes *_LEVELED.clo)
namtoclo level new.clo --level-match favourite.clo --in-place
namtoclo midi-list                                          # the GP-5 shows up as e.g. "GP-5:GP-5 MIDI 1 24:0"
namtoclo slots                                              # read SnapTone names from the pedal
namtoclo upload out/amp_NATIVE_GP5GP50_512.clo --slot 51    # user slots are 51-80
```

The SnapTone name shown on the pedal is the start of the file name, so rename a file before
uploading it if you want a different name.

### Output level

Converted SnapTones keep the loudness of the NAM capture they came from (the official algorithm
fits to 0.31 x the NAM output and never normalizes), and captures differ by 30 dB or more. The
`--level-target`, `--level-match`, `--gain-db` and `--peak-ceiling` options scale Block B, the
last and purely linear stage of the CLO, so they change only the volume, never the tone or the
gain feel.

The level is measured the way OpenGP5 NAM Loader's "Normalize" does it: plucked chords at -15 dBFS
peak, rendered through the CLO, K-weighted (ITU-R BS.1770), mean-square level in dB. The numbers
are in this converter's render domain, not the pedal's output dBFS, which is unknown. Treat them as
relative: try a target such as -18, compare with the factory models on the pedal, and adjust by
ear. Or match everything to one converted file whose level you already like. Raise the level a
few dB at a time: how much headroom the GP-5 has after the SnapTone block is untested.

`--level-target` and `--level-match` are mutually exclusive. `--gain-db` adds to either, or on its
own applies a fixed change. `--peak-ceiling` (optional) caps the gain so the render's peak stays
below that value. Gain is clamped to +/-40 dB.

## Permissions

Desktop sessions can normally use `/dev/snd/seq` directly. Over SSH, or if `midi-list` reports
that it cannot open the ALSA sequencer, add yourself to the `audio` group and log in again. Close
other editors that are talking to the pedal before uploading.

## What changed for Linux

- `CMakeLists.txt`: accepts Linux; Linux builds `src/platform/linux/` and links ALSA; installs
  `nam_input_wav.wav`.
- `src/platform/linux/platform_linux.cpp`: the `platform.hpp` seam (`/proc/self/exe`; UTF-8 code
  copied from the macOS file).
- `src/platform/linux/midi_transport_alsa.cpp`: `MidiTransport` over the ALSA sequencer, with
  RtMidi-style port names so the existing GP-5/GP-50 name detection works unchanged, and SysEx
  reassembly for messages the kernel splits.
- `cmake/patch_r8brain_template_shadow.cmake`: also adds `#include <stdint.h>` to r8brain 3.7 (GCC
  15 no longer pulls it in indirectly).
- `src/cli/main.cpp`: on Linux, wide-string output goes through UTF-8 on the narrow streams
  (with libstdc++, mixing `std::wcout` and `std::cout` on stdout silently drops the narrow
  output, which included the result lines); new `level` command and leveling options for
  `convert`. `midi-list --json` reports ids as `alsa:<client>:<port>` on Linux.
- `src/core/loudness.{hpp,cpp}`: level measurement and Block B scaling.
