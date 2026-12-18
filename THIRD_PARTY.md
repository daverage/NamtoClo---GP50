# Third-party components

## NeuralAmpModelerCore

NAM model inference uses NeuralAmpModelerCore v0.5.4, compiled into the application at build time. NeuralAmpModelerCore is MIT-licensed and includes its own third-party components under their respective licenses.

## r8brain-free-src

Sample-rate conversion uses `r8brain-free-src` (MIT), compiled into the application.

## Ooura FFT4G / SoXR source

The converter uses Takuya Ooura's FFT4G RDFT implementation from the SoXR 0.1.3 source tree, compiled directly into the application.

The corresponding upstream license files/notices should be preserved when distributing compiled builds.

## OpenGP5 NAM Loader (level measurement method)

`src/core/loudness.cpp` ports the plucked-chord level reference signal (`calib_synth.py`) and the
"Normalize" level measurement of OpenGP5's NAM Loader (https://github.com/OpenGP5/OpenGP5),
MIT License, Copyright (c) 2026 the OpenGP5 contributors.

## libebur128 (K-weighting filter design)

The ITU-R BS.1770 K-weighting filter design in `src/core/loudness.cpp` follows libebur128
(https://github.com/jiixyj/libebur128), MIT License, Copyright (c) 2011 Jan Kokemüller.
