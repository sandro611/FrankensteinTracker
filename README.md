# FrankensteinTracker2

An eight-track, sample-based tracker instrument as an x64 VST3 plugin.

Notes run down the screen, tracks run across, and each line carries a note, a
slice, a velocity and one effect command. Effects are **per note** and timed
within the line, so a note can start late or stop early inside its own row.

## The six effects

| Command | Letter | What it does | Values |
|---|---|---|---|
| Pitch Slide | `B` | Slides to the next note on the track | `x` speed |
| Vibrato | `4` | Pitch modulation while the note sounds | `x` speed, `y` depth |
| Arpeggio | `0` | Cycles root, +x, +y semitones | `x` first interval, `y` second |
| Note Roll | `E` | Repeats the note | `x` repeats per row, `y` rows |
| Note Delay | `D` | Starts the note part-way into the line | `x` ticks (0–5) |
| Note Cut | `C` | Stops the note part-way into the line | `x` ticks (0–5) |

Each line is divided into **6 ticks**. Delay and cut are measured in those, so
`D03` starts the note halfway through the row and `C02` stops it a third of the
way in. This is why the engine has a tick clock per voice rather than a set of
flags set at trigger time.

## Building on Windows

Requires Visual Studio 2022 and CMake 3.22 or newer. JUCE is fetched
automatically at configure time, so the first build needs a network connection.

```powershell
git clone <your-repository-url>
cd FrankensteinTracker2
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

The bundle is created at:

```
build/FrankensteinTracker2_artefacts/Release/VST3/FrankensteinTracker2.vst3
```

Copy the whole `.vst3` folder into `C:\Program Files\Common Files\VST3`, then
rescan plugins in your DAW.

## Sample library

Point the plugin at a folder once and it remembers it, in a settings file under
your per-user application data directory — not inside any project, so a project
moved to another machine does not lose it.

**LIB FOLDER** chooses the folder, **SCAN** rescans it, and the list shows the
audio files in it. Double-click a filename to load it into the selected track.

**SAVE CHOPS** writes the sample and one WAV per slice into a subfolder named
after the sample. The chops are cut at the slice markers you set, so what you
see in the waveform is what lands on disk.

## Known limitations

- Samples are loaded from their file path. If the file moves, the plugin reports
  it as missing rather than reloading it — the library is the way back.
- The library scans its folder when the list is redrawn. A folder with many
  thousands of files will feel sluggish.
- Sample files are limited to 16 million frames.

## Layout

```
Source/
  Shared.h        colours, formatting helpers
  Processor.h/.cpp  audio engine, pattern state, sample library
  Editor.h/.cpp     window, layout and wiring
```

## Licence

MIT.
