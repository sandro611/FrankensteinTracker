# FrankensteinTracker

An eight-track vertical sample tracker instrument, built as a 64-bit VST3.

## Tracker workflow

* 8 sample tracks and 16 patterns
* 16, 32, 64 or 128 lines per pattern
* A 16-button clip launcher maps Clip 01-16 to Pattern 01-16
* Load WAV, AIFF, FLAC or OGG samples into each track
* Slice a sample into 1, 2, 4, 8, 16 or 32 equal parts, or drag the slice markers yourself
* Click a line to highlight it, double-click a cell to write or clear a note
* Two effect slots per line, each with an amount and three shape controls

## Effects

Seven effects, each with its own shape controls:

| Effect | Shape controls |
|---|---|
| Reverse | crossfade, pre-delay, level |
| Echo | delay time, feedback, spread |
| Reverb | size, damping, spread |
| Distortion | drive, tone, level |
| Granular | grain size, spray, shimmer |
| Time Stretch | depth, window, drift |

## Hotkeys

* `1` - `7` pick the effect for slot 1 and write it to the highlighted line
* `Shift` + `1` - `7` do the same for slot 2
* `Enter` writes the slot the selector shows
* Up / down step through the effects

## Building on Windows

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

The VST3 bundle appears at:

```
build/FrankensteinTracker_artefacts/Release/VST3/FrankensteinTracker.vst3
```

Copy the whole `.vst3` folder into `C:\Program Files\Common Files\VST3` and rescan plugins in your DAW. GitHub Actions builds the same x64 Release target and uploads the bundle as an artifact.
