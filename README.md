# MLDPlayer

A small C++17 player for DoCoMo MFi (`.mld`) music. It parses MFi tracks and
renders them to PCM in the application; it does not send MIDI to a synthesizer.

The renderer uses a built-in oscillator-based approximation and the published
PSMPlayer-style mapping for standard instrument codes. It also decodes the
G.726 4-bit sampled-audio resources used by the supplied archive. This is not
an emulation of the original phone sound chip, so timbres can differ from
PSMPlayer.

For the archive's second track, the MFi bank/program events select several
lead, bass and string-family programs, plus percussion on channel 10.
The software renderer approximates these with band-limited harmonic
oscillators and synthesized drum sounds; it does not use samples from the
reference recording. A comparison with the provided “Virus Busting” MP3 found
the same approximate note timing after a start offset of about 0.6 seconds.
The recording is polyphonic, so individual instrument envelopes and exact
patches could not be determined reliably from it.
Synthesized percussion hits use repeatable, note-specific noise sequences, so
repeated hits vary without making renders nondeterministic.
MFi modulation-depth events now add a restrained 5.2 Hz pitch vibrato to
active notes, with changes applied at their event times.
The separately supplied stems were used only to adjust the relative mix:
percussion is emphasized, bass is restrained, and lead parts are slightly
backed off. The stems are not included in this repository.
Their repeated sections also indicate a roughly 46.34-second cycle for this
track; the loop marker now sets the playback period rather than the padded WAV
length. The supplied MIDI transcriptions show partial pitch and onset agreement
with the MLD, but their note durations and alignments differ, so they are not
used to replace the MLD events. They do not contain the reference timbres.

## Build with Visual Studio 2019

Install the Visual Studio 2019 C++ workload. Open `MLDPlayer.sln`, select
`mldplayer` as the startup project, choose x64 or Win32 and build. The solution
includes the `mld_tests` project; run its executable from the IDE or command
line to run the focused tests.

The same projects can be generated with CMake:

```powershell
cmake -S . -B build -G "Visual Studio 16 2019"
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

## Play

Pass an MLD file, a folder containing MLD files, or a ZIP archive:

```powershell
build\Release\mldplayer.exe C:\music\mld.zip
```

For ZIP input, the program uses Windows PowerShell and .NET's built-in ZIP
support to extract the archive to a temporary directory. When multiple songs
are found, select one from the displayed list. Windows plays the rendered PCM
directly through the standard Windows audio output. Songs with an infinite
MFi loop starting at tick zero repeat at the loop marker until you press Enter;
notes and sampled audio extending past the marker wrap into the next cycle.

On non-Windows systems, an individual `.mld` file can be rendered to
`mldplayer-output.wav`; ZIP extraction and audio-device playback are Windows
features.

## Scope

The renderer supports ordinary MFi note, tempo, volume, pan, and program
events, plus the 4-bit G.726 sampled-audio resources present in the supplied
archive. Finite loops, loops with an intro, and machine-specific synthesized
patches are not emulated yet. The code intentionally avoids MIDI output and
external soundfont/synthesizer dependencies.
