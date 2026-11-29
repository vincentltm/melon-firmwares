# Melon-Granular

A granular synthesis engine for the HAGIWO MOD2 (Melon) module.

**Status:** v1.0 — Feature-complete

## Features

- **Dual Mode:** Live audio effect (Mode A) or standalone granular synth (Mode B)
- **32-Voice Grain Pool** with Cubic Hermite Interpolation for pristine playback
- **4.5-Second Live Buffer** for capturing and scrubbing live audio
- **Algorithmic Reverb** (Freeverb: 8 comb + 4 allpass) with adjustable mix and size
- **Triangle-to-Random LFO** modulating grain position, with automatic IN2 clock sync
- **5-Page Menu System** inspired by Mutable Instruments Clouds (Grain, Tone, Mix, LFO, Reverb)
- **Feedback & Smear:** Audio-rate feedback loop in Effect mode; micro-pitch Smear in Synth mode
- **1V/Oct Pitch Tracking** in synth mode (Mode B)
- **4 Factory Textures** (Rich Saw, FM Bell, Vocal Pad, Noise) + user PROGMEM sample slots
- **Audiophile Engine:** Triple DC blockers, analog-style input saturation, and Sigma-Delta noise shaped output

## Hardware

| Pin | Function |
|-----|----------|
| A0 (Pot 1) | Page-dependent parameter 1 |
| A1 (Pot 2) | Page-dependent parameter 2 |
| A2 (Pot 3 + CV) | Audio input / 1V/Oct pitch |
| GPIO7 (In1) | Grain trigger (external) |
| GPIO0 (In2) | LFO sync / reset |
| GPIO6 (Button) | Page cycle / Freeze / Mode toggle |
| GPIO1 (Out) | PWM audio output @ 44.1kHz |
| GPIO5 (LED) | WS2812B status indicator |

## Button Controls

- **Short press:** Cycle through 4 pages (Engine → Motion → Sample → Space)
- **1-second hold:** Toggle Freeze (Mode A only — captures current buffer)
- **3-second hold:** Toggle between Effect (A) and Synth (B) mode

## Pages

| Page | LED Color | Pot 1 | Pot 2 |
|------|-----------|-------|-------|
| **1. Grain** | 🔴 Red | Position (Scrub buffer) | Density (Center=0. Left=Straight, Right=Jittered) |
| **2. Tone** | 🟠 Orange | Size (10ms – 500ms) | Envelope Shape (Smooth Hann → Punchy Percussive) |
| **3. Mix** | 🟡 Yellow | Wet/Dry Mix / Sample Select (0=Live Buffer) | Effect: Feedback / Synth: Smear |
| **4. LFO** | 🟢 Green | LFO Shape & Speed (Slow Tri → Fast Random) | LFO Modulation Strength |
| **5. Reverb**| 🔵 Blue | Reverb Mix | Reverb Size |

*Note on Density (Red P2):* Turning the knob left of center increases the rate of periodic, metronome-like grains. Turning the knob right of center increases the rate of a randomized "cloud" of grains (scattered timing and position). Center is a dead zone (0 density, external triggers only).*

## Adding Your Own Samples

### Web Tool (Recommended)

Open `tools/sample_converter.html` in any browser. Drag in your audio files (WAV, MP3, OGG, FLAC), trim them visually, and download a ready-to-use `grains_samples.h`. Drop it into the `grains/` folder and reflash.

### Manual Workflow

1. Convert your WAV to 16-bit mono 44.1kHz PCM:
   ```
   ffmpeg -i your_file.wav -ar 44100 -ac 1 -f s16le -acodec pcm_s16le raw.pcm
   xxd -i raw.pcm > my_sample.h
   ```
2. Edit the output to use `const int16_t PROGMEM` arrays
3. Add a `SampleDescriptor` entry to the `USER_SAMPLES` array in `grains_samples.h`

**Memory budget:** The RP2350 has 2MB of program storage. The core firmware uses ~100KB, leaving nearly 1.9MB for samples. At 44.1kHz 16-bit (~88.2 KB/sec), you can store up to **~20 seconds** of total audio across all your user slots!

## Building

1. Install the [arduino-pico](https://github.com/earlephilhower/arduino-pico) core
2. Select board: **Seeed XIAO RP2350** (or similar RP2350 board)
3. Open `grains.ino` in Arduino IDE
4. Install libraries: `Adafruit NeoPixel`, `Bounce2`
5. Upload

## File Structure

```
grains/
├── grains.ino          ← Main firmware
├── grains_samples.h    ← User sample storage (PROGMEM)
├── SPEC.md             ← Technical specification
└── README.md           ← This file
```

## License

CC0 1.0 Universal — Public Domain Dedication
