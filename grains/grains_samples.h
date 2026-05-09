/*
  grains_samples.h — User Sample Storage for Melon-Granular
  
  HOW TO ADD YOUR OWN SAMPLES:
  ────────────────────────────────────────────────────────────────
  
  1. Convert your audio file to 16-bit signed PCM, mono, 44100Hz:
     
       ffmpeg -i your_file.wav -ar 44100 -ac 1 -f s16le -acodec pcm_s16le raw.pcm
  
  2. Convert the raw PCM to a C array using xxd:
     
       xxd -i raw.pcm > my_sample.h
     
     Then edit the output to:
       - Change the array type to `const int16_t PROGMEM`
       - Divide the byte count by 2 for the sample count
  
  3. Or use the companion web tool (melon-flasher) which handles conversion
     and merges samples directly into the UF2 file.
  
  4. Add your sample below following the pattern of the example entries.
     
  5. Register it in the USER_SAMPLES array at the bottom of this file.
  
  MEMORY BUDGET:
    - Flash (program memory / PROGMEM): 2MB+ available on XIAO RP2350
    - Each second of audio @ 44.1kHz 16-bit = ~86KB
    - Maximum recommended: ~10 seconds total (~860KB)
    - The grain buffer (SRAM) is 240,000 samples (~5.4 seconds)
    - Samples longer than the grain buffer will be truncated on load
  
  SAMPLE FORMAT:
    - 16-bit signed integers (-32768 to 32767)
    - Mono, 44100Hz sample rate
    - Stored in PROGMEM (flash, not SRAM)
*/

#pragma once
#include <stdint.h>

// ── Sample Descriptor ────────────────────────────────────────────────────────
struct SampleDescriptor {
  const int16_t* data;    // Pointer to PROGMEM sample data
  uint32_t       length;  // Number of samples (NOT bytes)
  const char*    name;    // Human-readable name (for serial debug)
};

// ═════════════════════════════════════════════════════════════════════════════
//  USER SAMPLES — Add your PROGMEM sample arrays here
// ═════════════════════════════════════════════════════════════════════════════

// Example: A short sine burst (32 samples — just a placeholder to show format)
// Replace this with real audio data converted from WAV files
const int16_t sample_sine_burst[32] PROGMEM = {
  0, 6393, 12539, 18204, 23170, 27245, 30273, 32137,
  32767, 32137, 30273, 27245, 23170, 18204, 12539, 6393,
  0, -6393, -12539, -18204, -23170, -27245, -30273, -32137,
  -32767, -32137, -30273, -27245, -23170, -18204, -12539, -6393,
};

/*
  ── HOW TO ADD A REAL SAMPLE ──────────────────────────────────────────────
  
  Uncomment and fill in a block like this:
  
  #define MY_SAMPLE_LEN 44100  // 1 second @ 44.1kHz
  const int16_t my_sample[MY_SAMPLE_LEN] PROGMEM = {
    // paste your converted PCM data here...
    0, 123, 456, 789, ...
  };
  
  Then add it to the USER_SAMPLES array below.
*/

// ═════════════════════════════════════════════════════════════════════════════
//  SAMPLE REGISTRY — Add your samples to this array
// ═════════════════════════════════════════════════════════════════════════════
// The firmware will show these AFTER the 4 built-in factory textures.
// Total slots available: up to 12 (4 factory + 8 user)

const SampleDescriptor USER_SAMPLES[] = {
  // { data_pointer, sample_count, "Name" },
  { sample_sine_burst, 32, "Sine Burst" },
  // Add more entries here:
  // { my_sample, MY_SAMPLE_LEN, "My Sample" },
};

const int NUM_USER_SAMPLES = sizeof(USER_SAMPLES) / sizeof(USER_SAMPLES[0]);
