# foo_input_gcsf

foobar2000 input component for GCSF rips (`.minigcsf`). It uses the same player core as `gcsfplay`. The player core runs
the game code on an emulated GameCube: the OS, the sound library and the DSP program of the game.

**Status:** the component builds with Apple Clang for foobar2000 on macOS. It builds with clang-cl for 32-bit and 64-bit
foobar2000 on Windows. In tests on Windows, 32-bit and 64-bit foobar2000 load, decode, play and seek rips. `ctest`
covers the player core.

## Features

- Like kode54's PSF-family components, the component shows tags as metadata: `game` as album, `year` as date, and
  `replaygain_*` as ReplayGain. Tags can be edited. Editing rewrites the tag area and keeps `_lib`, `length`, `fade`,
  `loop_start`, `loop_length`, `volume` and `gcsf_var`.
- Length and fade come from the `length` and `fade` tags. Files without a length tag play for the default length and
  fade. They stop early when the sound ends by itself.
- Each track plays as a soundtrack album plays it: from the first sound, after 0.5 s of silence, with 1 s of silence
  after it. A loop plays the passes in its tags, or another number of passes with its `loop_start` and `loop_length`
  tags.
- Advanced preferences › Decoding › GCSF decoder: default length and fade, the curve of the fade, endless playback,
  rendering ahead, and the settings of an album track: skip silence at the start, the silences before and after a track,
  the loops, one pass for long loops, the fade length for loops, ignore length and fade tags, and skip silence at the
  end. Endless playback and rendering ahead apply to playback only, never to conversion or scanning.
- During playback, the component renders ahead on a separate thread as fast as the CPU allows. It buffers up to 10
  minutes and 10 seconds of audio (about 75 MiB). That holds a whole track of up to 10 minutes and its fade. `gcsfrip`
  gives a longer length only to music whose two passes take longer. Seeking within the buffer is instant. Seeking
  further ahead waits for rendering to reach the requested position. Rendering ahead keeps one CPU core busy until it
  reaches the end of the track or the buffer limit. Longer tracks also save the state of the emulation every 2 seconds.
  Seeking back before the buffered audio restores the latest state before the target and renders from there. At most 128
  states are kept. The intervals between them grow as the track continues. With rendering ahead turned off, every track
  saves states. Seeking past what has played then renders up to the target.
- Output is 16-bit stereo at 32,028 Hz, the rate of the GameCube audio interface, rounded down. A file that plays the
  drive's audio stream outputs 48,042 Hz, the interface's rate with the stream. It isn't resampled.

## Building

You need the foobar2000 SDK, from <https://www.foobar2000.org/SDK>. Unpack it and use the folder containing `pfc` and
`foobar2000` as the SDK path below. A newer SDK than the one the component was last built with may require changes to
`xsflib_add_foobar2000_component` in `externals/xsflib/cmake/XsflibApps.cmake`.

**On macOS:** you need the Xcode command line tools (`xcode-select --install`), CMake 3.20 or later, and the SDK
unpacked somewhere (`tar -xf SDK-<date>.7z` unpacks it on macOS).

```
cmake -S . -B build-fb2k -DCMAKE_BUILD_TYPE=Release -DFOOBAR2000_SDK_DIR=/path/to/SDK \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0
cmake --build build-fb2k --target foo_input_gcsf
```

This produces `build-fb2k/plugins/foobar2000/foo_input_gcsf.component`, a bundle for Apple Silicon Macs. It runs on
macOS 11 or later. The projects of the SDK have the same minimum. Without the two `CMAKE_OSX_` options, the bundle only
runs on the architecture of the Mac that built it. For a `.fb2k-component`, put the bundle in a `mac` folder inside a
zip. The bundle is signed ad hoc. It has no Developer ID signature and isn't notarized.

**On Windows:** you need Visual Studio 2022 or later with the C++ workload and the "C++ Clang tools for Windows"
component, plus CMake 3.20 or later.

```
cmake -S . -B build-fb2k -A x64 -T ClangCL -DFOOBAR2000_SDK_DIR=C:/path/to/SDK
cmake --build build-fb2k --config Release --target foo_input_gcsf
```

This produces `build-fb2k/plugins/foobar2000/Release/foo_input_gcsf.dll`. For a `.fb2k-component`, zip the DLL. For
64-bit foobar2000 v2, put the DLL in an `x64` folder inside the zip. For 32-bit foobar2000, configure with `-A Win32 -T
ClangCL` and put that DLL at the top level of the zip. With the 64-bit DLL in `pkg\x64`, `tar` on Windows makes the zip:
`tar -a -c -f foo_input_gcsf.zip -C pkg x64`. Add `foo_input_gcsf.dll` after `x64` for a 32-bit DLL in `pkg` itself.
Then rename the zip to `foo_input_gcsf.fb2k-component`. `Compress-Archive` in Windows PowerShell writes the name of the
folder with a backslash. The zip format doesn't allow that. foobar2000 doesn't recognize such a package. Omitting `-T
ClangCL` selects MSVC. MSVC builds aren't supported.

The build compiles the SDK's `pfc`, `foobar2000/SDK` and `foobar2000/foobar2000_component_client` sources directly. On
Windows it links `foobar2000/shared/shared-<arch>.lib` (or `shared.lib`). On macOS it compiles the parts of
`foobar2000/shared` and the Objective-C++ files that the Xcode projects of the SDK build. If the SDK layout has changed,
adjust `xsflib_add_foobar2000_component`.

On Windows everything is built with the static C runtime (`/MT`). The component then requires no runtime DLLs. On macOS
it uses only the system libraries.

## Performance

Playback runs on one CPU core. Most of the time goes to emulating the DSP and the GameCube CPU. A 64-bit build is faster
than a 32-bit one. A clang-cl build is faster than an MSVC one. Use 64-bit foobar2000 and the 64-bit component if your
other components support them.

## Licence

Like the rest of GCSF, the component is MIT-licensed. It contains xsflib and ntdlib (both MIT) and uses zlib. Ship
`LICENSE` and `THIRD-PARTY-NOTICES.md` (or their text) with a build. `THIRD-PARTY-NOTICES.md` contains the licences of
xsflib and ntdlib. Nothing in the component is GPL. It can therefore be distributed as a foobar2000 component.
