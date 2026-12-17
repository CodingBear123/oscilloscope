# Oscilloscope

A real-time oscilloscope plugin (VST3 / AU / Standalone) written in C++ with [JUCE](https://juce.com).
It passes audio through untouched and draws a steady, readable picture of the waveform, so you can see the shape
of a drum hit or how a sound sits in time.

![The oscilloscope in Sync mode, showing one bar of a kick and snare beat on the beat grid](docs/screenshot.png)

## Features

- **Transient-triggered capture**: waits for a hit, records it, and stops when the sound goes quiet, so every hit
  lands in the same place on screen
- **Tempo sync**: back-to-back windows of a fixed length, in bars (following the host's tempo and time signature)
  or in Hz
- **Time grid** in bar fractions or milliseconds, with the host's tempo and metre in the header
- **Freeze and Reset**: Space in the Standalone; in a DAW, stopping the transport freezes and starting lets go
- **Resizable window**: any width and height, saved with the session; the trace is drawn in real screen pixels, so
  it stays sharp on Retina displays

## How it works

- **Envelope follower with hysteresis.** A one-pole follower tracks the level. A capture starts above −36 dB and
  only counts as finished once it has stayed below −48 dB for 0.3 s, so a decaying tail doesn't flicker on and off.
- **Onset detection.** A second, slower envelope tells a new hit apart from the tail of the last one: when the fast
  envelope jumps well above the slow one, a new hit has landed. That lets rhythmic hits re-trigger even when the
  sound never goes fully quiet between them.
- **Lock-free hand-off.** The audio thread writes into one of two buffers while the editor reads the other, and
  publishes finished captures with atomics. It never allocates, locks or waits.
- **Drawing** runs on a 60 Hz timer in the editor, decoupled from the audio rate.

The processor is in `Source/PluginProcessor.*` and the editor (drawing, grid, controls) in `Source/PluginEditor.*`.

## Building

Needs macOS, Xcode and JUCE 9 (with its Projucer).

1. The look is shared with my other plugins: this project includes `../Design/Code/MangrooveStyle.h`, so that file must
   sit in a `Design` folder (the Mangroove design repo) next to this repo's folder.
2. Open `NewProject.jucer` in the Projucer, set the JUCE modules path, and save. This writes `Builds/` and
   `JuceLibraryCode/`.
3. Build:

```bash
xcodebuild -project Builds/MacOSX/Oscilloscope.xcodeproj -scheme "Oscilloscope - All" -configuration Release
```

## Status

Builds and passes `auval` on macOS (Apple Silicon). Not yet tested across DAWs; Windows builds are planned.

## Licence

My code is under the [MIT licence](LICENSE). The bundled fonts (Inter, JetBrains Mono) are under the SIL Open Font
License. JUCE is licensed separately by its authors.
