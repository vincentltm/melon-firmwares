# Generative Drum Synthesizer

A state-of-the-art 16-kit, 3-voice drum machine and generative groove engine for the RP2350. Built on a dual-core architecture running at 44.1 kHz, it combines circuit-modeled analog synthesis (Bridged-T kick, coupled dual-membrane snare, 808 Schmitt-trigger clusters), wavefolded industrial percussion (BIA style), a 4-point Cubic Hermite sample engine with hihat voice choking, a probabilistic Grids sequencer, and a master bus with tape delay, a Jon Dattorro figure-eight plate reverb, kick-to-FX sidechain ducking, an SSL-style glue compressor, and a multi-stage wavefolding DJ filter.

## Controls

| Control | Function |
|---|---|
| **POT1** | Current page parameter 1 (Pickup logic enabled) |
| **POT2** | Current page parameter 2 (Pickup logic enabled) |
| **IN1** | Trigger 1 (Kick) / Grids External Clock input / Delay Sync (Ext Audio) |
| **IN2** | Trigger 2 (Snare) / Grids Quantized 4-step Fill |
| **CV** | Trigger 3 (Hihat) / 1V/Oct Bassline pitch / Live External Audio input |
| **Button** | Navigation: Short (< 350ms) = Next page, Medium (350–1000ms) = Prev page, Long (> 1s) = Toggle Grids Mode |
| **OUT** | 10-bit PWM Audio Output @ 44.1 kHz (244 kHz carrier) |

> [!NOTE]
> **POT3 & CV Jack**: On the Melon hardware, POT3 is passively summed with the CV input into an inverting op-amp stage. When using the CV jack as Trigger 3 (Hihat), keep **POT3 turned fully counter-clockwise (CCW)** for clean, maximum-sensitivity trigger detection.

## Navigation and Interface
The UI consists of 8 pages, navigated via push button with WS2812B RGB LED color indication:

- **1. Red:** Kick (Pot 1: Pitch & Punch Snap / Beater Click Morph, Pot 2: Decay & Analog Saturation Drive)
- **2. Orange:** Snare (Pot 1: Tune, Shell Tension & Wire Cutoff Morph, Pot 2: Snappy Decay & Woody Rim vs Sizzle Wash)
- **3. Yellow:** Hihat (Pot 1: Cluster Tuning, Tone & Modern Noise Sizzle Morph, Pot 2: Decay, Choke & Resonant Bloom)
- **4. Cyan:** Tape Delay (Pot 1: Time / Clock Division, Pot 2: Feedback & Mix)
- **5. Green:** Plate Reverb (Pot 1: Decay Length, Pot 2: Reverb Mix)
- **6. Blue:** Master DJ (Pot 1: LP/HP Resonant Filter, Pot 2: Drive & Multi-Stage Wavefold)
- **7. Purple:** Kit Selection (Pot 1: Kit Select, Pot 2: Master Volume Trim)
- **8. Ice White:** Grids Sequencer (Pot 1: X Map Pattern Style, Pot 2: Y Map Event Density)

## Grids Sequencer
The module features a 3-track probabilistic sequencer inspired by Mutable Instruments Grids. In Grids Mode, it generates beats driven by an external clock on **IN1**:
- **Pot 1 (X)**: Navigates the 2D pattern map (groove style and rhythmic complexity).
- **Pot 2 (Y)**: Controls event probability density with dynamic accent tiers (ghost notes, standard hits, accented punch).
- **Trig 1 (IN1)**: External clock pulse input.
- **Trig 2 (IN2)**: Triggers a quantized 4-step maximum density fill.

## Drum Kits
On the Kit Configuration page (Purple), the first potentiometer selects one of 16 available kits (17 if a custom user kit is compiled):

- **Red:** 808 (Synthesized Bridged-T)
- **Orange:** 909 (Synthesized Punch)
- **Yellow:** Realistic (Physical Membrane & Waveguide)
- **Lime:** TR-808 (Sampled)
- **Green:** TR-909 (Sampled)
- **Spring Green:** TR-606 (Sampled)
- **Cyan:** LinnDrum (Sampled)
- **Light Blue:** Simmons SDS-V (Sampled)
- **Blue:** Rock Drumkit (Sampled)
- **Purple:** Grit / Lo-Fi (Sampled)
- **Crimson:** Industrial BIA (Wavefolded Kick, Inharmonic Snare, Metallic Clang)
- **Violet:** Modal Bells (Physical Modeling)
- **Magenta:** FM Percussion (2-Op Phase Modulation with Feedback)
- **Hot Pink:** Analog Toms (Pitch-Gliding Bridged-T)
- **White:** VA 303 Bassline (Diode-Ladder Saturation & Accent)
- **Amber:** External Audio FX Loop (Audio Input Processor)
- **Silver (Optional):** User Custom Sample Kit

## Master Bus & Sound Design
- **Jon Dattorro Plate Reverb:** Emulates the classic figure-eight plate reverb topology with 4 series allpass diffusers and cross-coupled damped delay lines for a dense, silky room wash without metallic resonance.
- **Kick-to-FX Sidechain Ducking:** Any time the kick strikes, wet delay and reverb returns are instantaneously ducked by ~13 dB and smoothly recover over 120 ms, keeping kick transients punchy and clear while ambient tails breathe between beats.
- **Multi-Stage Wavefolder:** On the Master DJ page, turning Pot 2 past 12 o'clock smoothly engages West-Coast wavefolding for aggressive, harmonically rich modular overdrive.

## Dual-Core Architecture
- **Core 0:** Manages UI, button state machine, pot sampling with pickup smoothing, EEPROM persistence, Grids sequencer logic, and WS2812B LED transmission.
- **Core 1:** Dedicated audio DSP running at 44.1 kHz. Isolation guarantees zero audio jitter or clicks from LED bitbanging or flash operations.

## Custom User Sample Kit
Custom drum samples can be compiled into the firmware:
1. Create a folder at `drums/samples/user`.
2. Add your 22kHz wav files named exactly `user_kick.wav`, `user_snare.wav`, and `user_hihat.wav`.
3. Run the master script: `python samples/process_samples.py`. This regenerates the entire `drum_samples.h`.
4. Flash the firmware. The custom kit will be accessible as Kit 16, immediately before the External Audio FX kit.

## Author

Vincent, with the help of Gemini.
