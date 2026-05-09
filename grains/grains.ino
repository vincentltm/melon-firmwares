/*
  Melon-Granular — v1.0
  Granular Synthesis Engine for HAGIWO MOD2 (Melon)
  Target: Seeed XIAO RP2350 (Dual-Core ARM Cortex-M33)

  Features:
    • 32-voice grain pool with Hann window envelopes
    • Triangle-to-Random morphing LFO with sync
    • Algorithmic Freeverb (8 comb + 4 allpass)
    • Mode A: Live granular effect  |  Mode B: Granular synth
    • 4 factory textures + user PROGMEM sample slots
    • Freeze (captures current buffer state)
    • Soft saturation + output DC blocker

  --Pin assign---
  POT1     A0       Page-dependent parameter 1
  POT2     A1       Page-dependent parameter 2
  POT3+CV  A2       Audio Input (Effect) / 1V/Oct (Synth)
  IN1      GPIO7    Grain Trigger (rising-edge interrupt)
  IN2      GPIO0    LFO Sync / Reset
  BUTTON   GPIO6    Page Cycle (Short) / Freeze (1s) / Mode Toggle (3s)
  OUT      GPIO1    PWM audio output @ 44.1kHz
  LED      GPIO5    WS2812B status/page indicator

  CC0 1.0 Universal Public Domain Dedication
*/

#include <Arduino.h>
#include "hardware/pwm.h"
#include "hardware/irq.h"
#include "hardware/adc.h"
#include <math.h>
#include "grains_samples.h"
#include <LittleFS.h>

// ── WS2812B ──────────────────────────────────────────────────────────────────
#include <Adafruit_NeoPixel.h>
#define LED_PIN   5
#define LED_COUNT 1
Adafruit_NeoPixel led(LED_COUNT, LED_PIN, NEO_GRB + NEO_KHZ800);

// ── Button ───────────────────────────────────────────────────────────────────
#include <Bounce2.h>
Bounce2::Button button = Bounce2::Button();

// ── Pin Definitions ──────────────────────────────────────────────────────────
#define PWM_OUT_PIN    1   // Audio output
#define BUTTON_PIN     6   // Pushbutton (active-low)
#define TRIG_IN_PIN    7   // IN1: Grain trigger
#define SYNC_IN_PIN    0   // IN2: LFO sync / reset
#define LED_GPIO       5   // WS2812B data

// ── Audio Constants ──────────────────────────────────────────────────────────
#define SAMPLE_RATE    44100
#define PWM_AUDIO_WRAP 1023  // 10-bit PWM resolution for audio output (~244kHz carrier)
#define PWM_TIMER_WRAP   5668  // 250MHz / 5669 ≈ 44,100Hz sample rate timer

// ── Mode ─────────────────────────────────────────────────────────────────────
// false = Mode A (Live Effect), true = Mode B (Granular Synth)
volatile bool synthMode = false;
volatile bool freezeMode = false;  // Freeze: stop recording, keep current buffer

// ── Menu Pages ───────────────────────────────────────────────────────────────
// 0=Grain, 1=Tone, 2=Mix, 3=LFO, 4=Reverb
volatile int currentPage = 0;
#define NUM_PAGES 5

const uint32_t PAGE_COLORS[NUM_PAGES] = {
  0xFF0020,  // Grain  — Red
  0xFF6600,  // Tone   — Orange
  0xFFCC00,  // Mix    — Yellow
  0x00FF40,  // LFO    — Green
  0x0044FF,  // Reverb — Blue
};

// ── Parameters ───────────────────────────────────────────────────────────────
struct PageParams {
  float p1;
  float p2;
};
PageParams params[NUM_PAGES];

// ── Pot State (pickup logic + smoothing) ───────────────────────────────────
struct PotState {
  float locked_val;
  bool locked;
  float smoothed;  // EMA filtered value
};
PotState ps[2];

// ── ADC Globals ──────────────────────────────────────────────────────────────
volatile uint16_t global_a0_val = 2048;
volatile uint16_t global_a1_val = 2048;
volatile uint16_t global_a2_val = 2048;

// ── DC Blocker State (Input) ─────────────────────────────────────────────────
// Leaky integrator HPF: y[n] = x[n] - x[n-1] + R * y[n-1]
float dc_block_x_prev = 0.0f;
float dc_block_y = 0.0f;
const float DC_BLOCK_R = 0.995f;

// ── DC Blocker State (Output & Grains) ───────────────────────────────────────
float dc_out_x_prev = 0.0f;
float dc_out_y = 0.0f;
float grain_dc_x_prev = 0.0f;
float grain_dc_y = 0.0f;

// ── LED Trigger Sparkle ──────────────────────────────────────────────────────
volatile bool ledTrigReq = false;
bool ledTrigOn = false;
uint32_t ledTrigOffAt = 0;

// ── Button Timing ────────────────────────────────────────────────────────────
uint32_t btnPressStart = 0;
bool btnLongHandled = false;
bool btnMedHandled = false;

// ── PWM Audio ────────────────────────────────────────────────────────────────
uint sliceAudio, sliceIRQ;

// ── Grain Buffer ─────────────────────────────────────────────────────────────
// 400KB circular buffer @ 44.1kHz 16-bit = ~4.5 seconds
#define GRAIN_BUF_SAMPLES  (200000)  // 400KB / 2 bytes = 200000 samples
int16_t grainBuffer[GRAIN_BUF_SAMPLES];
volatile uint32_t grainWritePos = 0;

// ── Synth Mode State ───────────────────────────────────────────────────────
volatile uint32_t synthBufLen = GRAIN_BUF_SAMPLES;  // Length of loaded sample
volatile int currentSample = 0;       // Selected sample index (factory + user)
volatile float synthPitchInc = 1.0f;  // 1V/Oct derived pitch multiplier
#define NUM_FACTORY_SAMPLES 4
#define MAX_TOTAL_SAMPLES (NUM_FACTORY_SAMPLES + 8)  // 4 factory + up to 8 user

// 1V/Oct constants (matching braids firmware)
const float PITCH_OFFSET = 36.0f;  // Base MIDI note
const float ADC_VOLTS = 3.3f;
const float V_DIV_RATIO = 0.3333f;
const float NOTES_PER_OCTAVE = 12.0f;

// ── Grain Voice Pool ─────────────────────────────────────────────────────────
#define MAX_GRAINS 32

struct Grain {
  bool     active;
  float    readPos;
  float    phaseInc;
  float    envPhase;
  float    envPhaseInc;
  float    amp;
  float    envShape;     // 0.0 = Hann, 1.0 = sharp decay
};

Grain grains_pool[MAX_GRAINS];

// ── Feedback State ───────────────────────────────────────────────────────────
volatile float feedbackAmt = 0.0f;  // 0..1 from Mix page P2
float feedbackSample = 0.0f;        // Previous output fed back to buffer

// ── LFO State ──────────────────────────────────────────────────────────────
volatile float lfoPhase   = 0.0f;
volatile float lfoOutput  = 0.0f;
volatile float lfoStrength = 0.0f;  // LFO depth from Green P2
float lfoRandHeld   = 0.0f;
float lfoRandTarget = 0.0f;        // Next S&H random value (for interpolation)
bool  lfoRandReady  = false;
float lfoPrevPhase  = 0.0f;

// LFO clock sync state (IN2 tempo tracking)
volatile uint32_t lfoSyncLastUs = 0;
volatile uint32_t lfoSyncPeriodUs = 0;
volatile bool lfoSyncActive = false;

// Generate factory sample textures procedurally into grainBuffer
void loadFactorySample(int idx) {
  // Kill all active grains before rewriting buffer
  for (int i = 0; i < MAX_GRAINS; i++) grains_pool[i].active = false;

  uint32_t len = 0;
  switch (idx) {
    case 0: { // Rich Saw — multi-harmonic, ~2 seconds
      len = 88200;
      float baseFreq = 110.0f; // A2
      for (uint32_t i = 0; i < len; i++) {
        float t = (float)i / (float)SAMPLE_RATE;
        float s = 0.0f;
        for (int h = 1; h <= 8; h++) {
          float phase = fmodf(t * baseFreq * h, 1.0f);
          s += (2.0f * phase - 1.0f) / (float)h;  // Additive saw
        }
        // Gentle fade in/out
        float env = 1.0f;
        if (i < 2000) env = (float)i / 2000.0f;
        if (i > len - 2000) env = (float)(len - i) / 2000.0f;
        grainBuffer[i] = (int16_t)(s * 0.4f * env * 32767.0f);
      }
      break;
    }
    case 1: { // FM Bell — metallic texture, ~2 seconds
      len = 88200;
      float carrier = 220.0f;
      float modRatio = 3.51f;  // Inharmonic for bell character
      for (uint32_t i = 0; i < len; i++) {
        float t = (float)i / (float)SAMPLE_RATE;
        float env = expf(-t * 2.0f);  // Exponential decay
        float modIdx = 5.0f * env;
        float mod = sinf(2.0f * PI * carrier * modRatio * t) * modIdx;
        float s = sinf(2.0f * PI * carrier * t + mod) * env;
        grainBuffer[i] = (int16_t)(s * 0.7f * 32767.0f);
      }
      break;
    }
    case 2: { // Vocal Pad — formant-ish, ~2 seconds
      len = 88200;
      float f0 = 130.0f; // C3
      for (uint32_t i = 0; i < len; i++) {
        float t = (float)i / (float)SAMPLE_RATE;
        // Pulse wave with formant emphasis via additive synthesis
        float s = 0.0f;
        s += sinf(2.0f * PI * f0 * t) * 1.0f;
        s += sinf(2.0f * PI * f0 * 2.0f * t) * 0.8f;
        s += sinf(2.0f * PI * f0 * 3.0f * t) * 0.5f;
        s += sinf(2.0f * PI * 800.0f * t) * 0.2f;  // Formant 1
        s += sinf(2.0f * PI * 1200.0f * t) * 0.15f; // Formant 2
        float env = 1.0f;
        if (i < 4000) env = (float)i / 4000.0f;
        if (i > len - 4000) env = (float)(len - i) / 4000.0f;
        grainBuffer[i] = (int16_t)(s * 0.25f * env * 32767.0f);
      }
      break;
    }
    case 3: { // Noise Texture — filtered noise burst, ~2 seconds
      len = 88200;
      uint32_t rng = 42;
      float lpState = 0.0f;
      for (uint32_t i = 0; i < len; i++) {
        rng = rng * 1103515245 + 12345;
        float noise = ((float)(rng >> 8) / 8388608.0f) - 1.0f;
        // One-pole LPF at ~2kHz
        lpState += 0.25f * (noise - lpState);
        float env = 1.0f;
        if (i < 2000) env = (float)i / 2000.0f;
        if (i > len - 2000) env = (float)(len - i) / 2000.0f;
        grainBuffer[i] = (int16_t)(lpState * 0.8f * env * 32767.0f);
      }
      break;
    }
  }
  synthBufLen = len;
  grainWritePos = 0;
  Serial.print(F("Loaded sample: ")); Serial.println(idx);
}

// Load a user PROGMEM sample into the grain buffer
void loadUserSample(int userIdx) {
  if (userIdx < 0 || userIdx >= NUM_USER_SAMPLES) return;
  // Kill active grains
  for (int i = 0; i < MAX_GRAINS; i++) grains_pool[i].active = false;

  const SampleDescriptor &sd = USER_SAMPLES[userIdx];
  uint32_t len = sd.length;
  if (len > GRAIN_BUF_SAMPLES) len = GRAIN_BUF_SAMPLES;  // Truncate if too long

  // Copy from flash (PROGMEM) to SRAM grain buffer
  memcpy_P(grainBuffer, sd.data, len * sizeof(int16_t));
  synthBufLen = len;
  grainWritePos = 0;
  Serial.print(F("Loaded user sample: ")); Serial.println(sd.name);
}

// Unified sample loader: 0 = Live Buffer, 1..4 = Factory, 5+ = User
void loadSample(int idx) {
  if (idx == 0) {
    synthBufLen = GRAIN_BUF_SAMPLES;
    // If we are in Synth Mode, try to load the saved frozen buffer from Flash
    if (synthMode) {
      File f = LittleFS.open("/frozen.raw", "r");
      if (f) {
        f.read((uint8_t*)grainBuffer, sizeof(grainBuffer));
        f.close();
        Serial.println(F("Loaded frozen buffer from Flash"));
      } else {
        Serial.println(F("Loaded Live Buffer (Empty/RAM)"));
      }
    } else {
      Serial.println(F("Loaded Live Buffer (RAM)"));
    }
  } else if (idx <= NUM_FACTORY_SAMPLES) {
    loadFactorySample(idx - 1);
  } else {
    loadUserSample(idx - 1 - NUM_FACTORY_SAMPLES);
  }
}

int totalSampleCount() {
  return 1 + NUM_FACTORY_SAMPLES + NUM_USER_SAMPLES;
}

// ── Hann Window LUT ──────────────────────────────────────────────────────────
// Precomputed 1024-point Hann window for ISR efficiency
// w(n) = 0.5 * (1 - cos(2π * n / N))
#define HANN_LUT_SIZE 1024
float hannLUT[HANN_LUT_SIZE];

void initHannLUT() {
  for (int i = 0; i < HANN_LUT_SIZE; i++) {
    hannLUT[i] = 0.5f * (1.0f - cosf(2.0f * PI * (float)i / (float)HANN_LUT_SIZE));
  }
}

// Interpolated Hann lookup: phase is 0.0 .. 1.0
inline float hannEnvelope(float phase) {
  float idx = phase * (float)(HANN_LUT_SIZE - 1);
  int i0 = (int)idx;
  int i1 = i0 + 1;
  if (i1 >= HANN_LUT_SIZE) i1 = HANN_LUT_SIZE - 1;
  float frac = idx - (float)i0;
  return hannLUT[i0] + (hannLUT[i1] - hannLUT[i0]) * frac;
}

// Interpolated Hann lookup: phase is 0.0 .. 1.0
volatile uint32_t fast_rand_seed = 12345;
uint32_t fast_rand() {
  fast_rand_seed = (1103515245 * fast_rand_seed + 12345);
  return fast_rand_seed;
}
float fast_randf() {
  return (float)(fast_rand() & 0xFFFF) * (1.0f / 65536.0f);  // 0.0 .. ~1.0
}

// ── Grain Spawning ───────────────────────────────────────────────────────────
// Called from ISR context — must be fast and lock-free
void spawnGrain() {
  int slot = -1;
  for (int i = 0; i < MAX_GRAINS; i++) {
    if (!grains_pool[i].active) { slot = i; break; }
  }
  if (slot < 0) return;

  // Orange P1: Size (5ms to 500ms)
  float sizeParam = params[1].p1;
  float grainMs = 5.0f + sizeParam * 495.0f;
  float grainSamples = grainMs * (SAMPLE_RATE / 1000.0f);

  // Orange P2: Envelope shape (0=Hann, 1=sharp decay)
  float envShape = params[1].p2;

  // Red P1: Position (scrub through buffer)
  float posParam = params[0].p1;
  // LFO modulates position scaled by strength
  float lfoMod = lfoOutput * lfoStrength * 0.4f;
  posParam += lfoMod;
  if (posParam < 0.0f) posParam = 0.0f;
  if (posParam > 1.0f) posParam = 1.0f;

  // Red P2: Bipolar density — left=straight, right=jittered (time + position)
  float densP2 = params[0].p2;
  float jitter = 0.0f;
  
  if (densP2 > 0.55f) {
    // Right side: add random position scatter (spray)
    float distFromCenter = densP2 - 0.5f;
    jitter = (fast_randf() - 0.5f) * distFromCenter * 0.8f;
  }

  if (synthMode) {
    float bufLen = (float)synthBufLen;
    float posOffset = (posParam + jitter) * (bufLen - grainSamples);
    if (posOffset < 0.0f) posOffset = 0.0f;
    if (posOffset > bufLen - 1.0f) posOffset = bufLen - 1.0f;
    Grain &g = grains_pool[slot];
    g.active = true; g.readPos = posOffset;
    
    // Yellow P2 (Smear): Adds random micro-pitch deviation to blur the texture
    float smearAmt = params[2].p2;
    float pitchJitter = 1.0f + (fast_randf() - 0.5f) * smearAmt * 0.1f; // up to ±5% detune
    g.phaseInc = synthPitchInc * pitchJitter; 
    
    g.envPhase = 0.0f;
    g.envPhaseInc = 1.0f / grainSamples;
    g.amp = 0.8f + fast_randf() * 0.2f;
    g.envShape = envShape;
  } else {
    float posOffset = (posParam + jitter) * (float)(GRAIN_BUF_SAMPLES - (int)grainSamples);
    if (posOffset < 0.0f) posOffset = 0.0f;
    if (posOffset > (float)(GRAIN_BUF_SAMPLES - 1)) posOffset = (float)(GRAIN_BUF_SAMPLES - 1);
    float startPos = (float)grainWritePos - posOffset;
    if (startPos < 0.0f) startPos += (float)GRAIN_BUF_SAMPLES;
    Grain &g = grains_pool[slot];
    g.active = true; g.readPos = startPos;
    g.phaseInc = 1.0f; g.envPhase = 0.0f;
    g.envPhaseInc = 1.0f / grainSamples;
    g.amp = 0.8f + fast_randf() * 0.2f;
    g.envShape = envShape;
  }
}

// ── Internal Density Trigger ─────────────────────────────────────────────────
volatile uint32_t densityCounter = 0;
volatile uint32_t densityPeriod  = 4410;  // Default ~100ms between grains

  volatile uint32_t currentDensityThreshold = 0;
  volatile bool densityIsJittered = false;

// ── LFO ──────────────────────────────────────────────────────────────────────
// Runs at control rate (~200Hz from Core 0 loop) — not in the audio ISR.
// Output is read by spawnGrain() to modulate grain position.

// Triangle wave: phase 0..1 → output -1..+1
inline float lfoTriangle(float phase) {
  // Rising 0..0.5 → -1..+1, Falling 0.5..1.0 → +1..-1
  if (phase < 0.5f) return phase * 4.0f - 1.0f;
  else return 3.0f - phase * 4.0f;
}

// ── Reverb (Freeverb) ─────────────────────────────────────────────────────
// 8 parallel comb filters + 4 series allpass diffusers
// Comb lengths tuned for 44.1kHz, sized to fit SRAM alongside grain buffer
// Total reverb memory: ~28KB (8*820*4 + 4*120*4)
const int fv_cl[8] = {557, 593, 641, 677, 709, 743, 787, 811};  // Comb lengths
const int fv_al[4] = {113, 79, 61, 43};                          // Allpass lengths
float fv_cb[8][820];   // Comb buffers (max comb length = 811, pad to 820)
int   fv_cp[8] = {0};  // Comb buffer pointers
float fv_ab[4][120];   // Allpass buffers (max allpass length = 113, pad to 120)
int   fv_ap[4] = {0};  // Allpass buffer pointers
float fv_dmp[8] = {0}; // Comb damping state (one-pole LPF)
float rev_room_size = 0.84f;
float rev_damp = 0.25f;
volatile float rev_mix = 0.0f;  // Space page Pot 1 (params[3].p1)

void initReverb() {
  memset(fv_cb, 0, sizeof(fv_cb));
  memset(fv_ab, 0, sizeof(fv_ab));
  memset(fv_dmp, 0, sizeof(fv_dmp));
  for (int i = 0; i < 8; i++) fv_cp[i] = 0;
  for (int i = 0; i < 4; i++) fv_ap[i] = 0;
}

// ── Forward Declarations ─────────────────────────────────────────────────────
void updateLedPage();
void updateLedWithLFO();
void checkPickup(int idx, float current, float &param);

// ═════════════════════════════════════════════════════════════════════════════
//  CORE 1 — AUDIO ENGINE (PWM ISR)
// ═════════════════════════════════════════════════════════════════════════════

void on_pwm_wrap() {
  pwm_clear_irq(sliceIRQ);

  // --- ADC reads: ALL done in ISR to prevent mux conflicts between cores ---
  // A2 is read every sample (audio rate), A0/A1 at staggered intervals
  static uint16_t adc_cycle = 0;
  uint16_t raw_a2 = adc_read();  // A2 is always selected by default
  global_a2_val = raw_a2;

  adc_cycle++;
  if (adc_cycle == 100) {
    adc_select_input(0); adc_read(); global_a0_val = adc_read();
    adc_select_input(2); adc_read();  // Switch back to A2 immediately
  } else if (adc_cycle == 200) {
    adc_select_input(1); adc_read(); global_a1_val = adc_read();
    adc_select_input(2); adc_read();  // Switch back to A2 immediately
    adc_cycle = 0;
  }

  float audio_in = 0.0f;

  if (!synthMode && !freezeMode) {
    // --- Mode A (not frozen): Live audio input ---
    float x = ((float)raw_a2 - 2047.5f) * (1.0f / 2048.0f);
    
    // Remove DC offset (from Pot 3 / CV) to get pure AC audio
    dc_block_y = x - dc_block_x_prev + DC_BLOCK_R * dc_block_y;
    dc_block_x_prev = x;
    
    audio_in = dc_block_y;

    // Record into circular buffer (clamp to prevent int16_t overflow wrapping)
    float rec_samp = audio_in * 32767.0f;
    if (rec_samp > 32767.0f) rec_samp = 32767.0f;
    if (rec_samp < -32768.0f) rec_samp = -32768.0f;
    grainBuffer[grainWritePos] = (int16_t)rec_samp;
    grainWritePos++;
    if (grainWritePos >= GRAIN_BUF_SAMPLES) grainWritePos = 0;
  } else if (synthMode) {
    // --- Mode B: 1V/Oct pitch tracking from A2 ---
    // ADC → voltage → semitones → pitch multiplier
    float voltage = ((float)raw_a2 / 4095.0f) * ADC_VOLTS / V_DIV_RATIO;
    float semitones = voltage * NOTES_PER_OCTAVE - PITCH_OFFSET;
    // Clamp to reasonable range
    if (semitones < -36.0f) semitones = -36.0f;
    if (semitones > 48.0f) semitones = 48.0f;
    synthPitchInc = powf(2.0f, semitones / 12.0f);
    audio_in = 0.0f;
  }
  // Freeze mode: buffer stays static, no recording, no pitch tracking

  // --- Internal Density Trigger ---
  // Density can be 0 (no internal triggering, external only)
  if (densityPeriod > 0) {
    if (currentDensityThreshold == 0) currentDensityThreshold = densityPeriod;

    densityCounter++;
    if (densityCounter >= currentDensityThreshold) {
      densityCounter = 0;
      spawnGrain();
      ledTrigReq = true;

      // Calculate the next threshold for time-jittered density
      if (densityIsJittered) {
        // Random threshold from 0.1x to 1.9x the base period
        float r = fast_randf();
        currentDensityThreshold = (uint32_t)((0.1f + 1.8f * r) * (float)densityPeriod);
      } else {
        currentDensityThreshold = densityPeriod;
      }
    }
  } else {
    currentDensityThreshold = 0;
  }

  // --- Grain Engine: sum all active voices ---
  float grainSum = 0.0f;
  for (int i = 0; i < MAX_GRAINS; i++) {
    Grain &g = grains_pool[i];
    if (!g.active) continue;

    // Shaped envelope: morph between Hann and percussive decay
    // To prevent popping, the percussive shape has a fast 5% attack ramp
    float hann = hannEnvelope(g.envPhase);
    float percussive;
    if (g.envPhase < 0.05f) {
      percussive = g.envPhase * 20.0f; // 0.0 -> 1.0
    } else {
      float d = (1.0f - g.envPhase) / 0.95f; 
      percussive = d * d;  // quadratic decay
    }
    float env = hann * (1.0f - g.envShape) + percussive * g.envShape;

    // Read from buffer with Cubic Hermite Interpolation (much smoother than linear)
    uint32_t bufLimit = synthMode ? synthBufLen : GRAIN_BUF_SAMPLES;
    int pos0 = (int)g.readPos;
    int posM1 = pos0 - 1;
    int pos1 = pos0 + 1;
    int pos2 = pos0 + 2;

    if (posM1 < 0) posM1 += bufLimit;
    if ((uint32_t)pos1 >= bufLimit) pos1 -= bufLimit;
    if ((uint32_t)pos2 >= bufLimit) pos2 -= bufLimit;

    float frac = g.readPos - (float)pos0;
    
    float xm1 = (float)grainBuffer[posM1] * (1.0f / 32768.0f);
    float x0  = (float)grainBuffer[pos0]  * (1.0f / 32768.0f);
    float x1  = (float)grainBuffer[pos1]  * (1.0f / 32768.0f);
    float x2  = (float)grainBuffer[pos2]  * (1.0f / 32768.0f);

    float c = (x1 - xm1) * 0.5f;
    float v = x0 - x1;
    float w = c + v;
    float a = w + v + (x2 - x0) * 0.5f;
    float b_neg = w + a;
    float sample = ((((a * frac) - b_neg) * frac + c) * frac + x0);

    grainSum += sample * env * g.amp;

    // Advance read position and envelope
    g.readPos += g.phaseInc;
    float fBufLimit = (float)bufLimit;
    if (g.readPos >= fBufLimit) g.readPos -= fBufLimit;
    if (g.readPos < 0.0f) g.readPos += fBufLimit;

    g.envPhase += g.envPhaseInc;
    if (g.envPhase >= 1.0f) {
      g.active = false;  // Grain finished
    }
  }

  // --- Auto-gain: normalize by active voice count to prevent harsh stacking ---
  int activeCount = 0;
  for (int i = 0; i < MAX_GRAINS; i++) if (grains_pool[i].active) activeCount++;
  if (activeCount > 0) {
    // Gentler scaling than pure 1/sqrt(N) and add a slight boost
    grainSum *= 1.25f / powf((float)activeCount, 0.45f);
  }

  // --- Block DC from the Grain Engine before feedback & mix ---
  float grain_dc_tmp = grainSum - grain_dc_x_prev + DC_BLOCK_R * grain_dc_y;
  grain_dc_x_prev = grainSum;
  grain_dc_y = grain_dc_tmp;
  grainSum = grain_dc_tmp;

  // --- Wet/Dry Mix (Yellow P1) ---
  float wetDry = params[2].p1;
  float out = audio_in * (1.0f - wetDry) + grainSum * wetDry;

  // --- Feedback: feed output back into recording buffer ---
  if (!synthMode && !freezeMode && feedbackAmt > 0.001f) {
    uint32_t fbPos = (grainWritePos == 0) ? GRAIN_BUF_SAMPLES - 1 : grainWritePos - 1;
    float existing = (float)grainBuffer[fbPos] * (1.0f / 32768.0f);
    // Allow near-infinite feedback without blowing out, using tanhf to softly squash it
    float mixed = existing + grainSum * feedbackAmt * 0.95f;
    mixed = tanhf(mixed * 1.2f); // Gentle analog tape-style degradation
    grainBuffer[fbPos] = (int16_t)(mixed * 32767.0f);
  }

  // --- Reverb (Freeverb) ---
  // Blue P1 controls reverb send, Blue P2 controls room size
  if (rev_mix > 0.005f) {
    float dry = out;
    float rv_out = 0.0f;

    // 8 parallel Schroeder-Moorer comb filters with damping
    for (int i = 0; i < 8; i++) {
      float delayed = fv_cb[i][fv_cp[i]];
      fv_dmp[i] = delayed * (1.0f - rev_damp) + fv_dmp[i] * rev_damp;
      fv_cb[i][fv_cp[i]] = dry + fv_dmp[i] * rev_room_size;
      fv_cp[i] = (fv_cp[i] + 1) % fv_cl[i];
      rv_out += delayed;
    }

    // 4 series allpass diffusers
    for (int i = 0; i < 4; i++) {
      float delayed = fv_ab[i][fv_ap[i]];
      float ap_out = -rv_out * 0.5f + delayed;
      fv_ab[i][fv_ap[i]] = rv_out + delayed * 0.5f;
      fv_ap[i] = (fv_ap[i] + 1) % fv_al[i];
      rv_out = ap_out;
    }

    out = dry + rv_out * 0.15f * rev_mix;
  }

  // --- Output DC Blocker (removes Reverb/PWM offset drift) ---
  float dc_out_tmp = out - dc_out_x_prev + DC_BLOCK_R * dc_out_y;
  dc_out_x_prev = out;
  dc_out_y = dc_out_tmp;
  out = dc_out_tmp;

  // --- Soft Saturation (add a little drive for makeup gain) ---
  out = tanhf(out * 1.5f);

  // --- 1st-order Sigma-Delta Noise Shaper + TPDF Dither ---
  static float pwm_err = 0.0f;
  float PWM_MID = (float)PWM_AUDIO_WRAP * 0.5f;
  
  // Scale to PWM range. 0.95 leaves a tiny headroom margin.
  float target_val = PWM_MID + out * PWM_MID * 0.95f;
  
  // Add a tiny bit of high-frequency dither (±0.5 LSB)
  float dither = (fast_randf() - 0.5f); 
  float val_to_quantize = target_val + pwm_err + dither;
  
  int val_int = (int)val_to_quantize;
  if(val_int < 0) val_int = 0;
  if(val_int > PWM_AUDIO_WRAP) val_int = PWM_AUDIO_WRAP;
  
  // Update error for the next sample
  pwm_err = val_to_quantize - (float)val_int;

  pwm_set_chan_level(sliceAudio, PWM_CHAN_B, (uint16_t)val_int);
}

// ═════════════════════════════════════════════════════════════════════════════
//  CORE 1 — SETUP & LOOP (Audio)
// ═════════════════════════════════════════════════════════════════════════════

void setup1() {
  delay(100);  // Let Core 0 finish pin init

  // --- Configure PWM for audio output (matches drums firmware pattern) ---
  pinMode(PWM_OUT_PIN, OUTPUT);
  gpio_set_function(PWM_OUT_PIN, GPIO_FUNC_PWM);
  sliceAudio = pwm_gpio_to_slice_num(PWM_OUT_PIN);
  pwm_set_clkdiv(sliceAudio, 1);
  pwm_set_wrap(sliceAudio, PWM_AUDIO_WRAP);  // 10-bit, ~244kHz carrier
  pwm_set_enabled(sliceAudio, true);

  // --- IRQ timer slice: drives 44.1kHz sample rate ---
  pinMode(2, OUTPUT);
  gpio_set_function(2, GPIO_FUNC_PWM);
  sliceIRQ = pwm_gpio_to_slice_num(2);
  pwm_set_clkdiv(sliceIRQ, 1);
  pwm_set_wrap(sliceIRQ, PWM_TIMER_WRAP);  // 250MHz / 5669 ≈ 44,100Hz
  pwm_set_enabled(sliceIRQ, true);
  pwm_clear_irq(sliceIRQ);
  pwm_set_irq_enabled(sliceIRQ, true);
  irq_set_exclusive_handler(PWM_IRQ_WRAP, on_pwm_wrap);
  irq_set_enabled(PWM_IRQ_WRAP, true);

  // --- Configure ADC for all inputs (owned exclusively by Core 1 ISR) ---
  adc_init();
  adc_gpio_init(26);  // A0 = GPIO26
  adc_gpio_init(27);  // A1 = GPIO27
  adc_gpio_init(28);  // A2 = GPIO28
  adc_select_input(2);  // Default to A2 (audio input)
}

void loop1() {
  // Audio is entirely interrupt-driven; nothing to do here.
  // Future: grain scheduling, voice allocation
  tight_loop_contents();
}

// ═════════════════════════════════════════════════════════════════════════════
//  CORE 0 — CONTROL LOGIC (Setup & Loop)
// ═════════════════════════════════════════════════════════════════════════════

// --- Grain trigger ISR (IN1 / GPIO7) ---
void isr_grain_trigger() {
  spawnGrain();
  ledTrigReq = true;
}

// --- LFO sync ISR (IN2 / GPIO0) — clock sync ---
void isr_lfo_sync() {
  uint32_t nowUs = micros();
  if (lfoSyncLastUs > 0) {
    uint32_t delta = nowUs - lfoSyncLastUs;
    if (delta > 10000 && delta < 5000000) {  // 0.2Hz..100Hz range
      lfoSyncPeriodUs = delta;
      lfoSyncActive = true;
    }
  }
  lfoSyncLastUs = nowUs;
  lfoPhase = 0.0f;  // Also reset phase on each clock pulse
}

void setup() {
  Serial.begin(115200);
  Serial.println(F("=== MELON-GRANULAR v1.0 ==="));

  if (!LittleFS.begin()) {
    Serial.println(F("Formatting LittleFS..."));
    LittleFS.format();
    LittleFS.begin();
  }

  // --- Pin setup ---
  // NOTE: ADC pins (A0, A1, A2) are initialized by Core 1 via adc_gpio_init()
  // Do NOT use analogRead() on Core 0 — all ADC access is in the ISR
  pinMode(TRIG_IN_PIN, INPUT);
  pinMode(SYNC_IN_PIN, INPUT_PULLDOWN);

  // --- Interrupts ---
  attachInterrupt(digitalPinToInterrupt(TRIG_IN_PIN), isr_grain_trigger, RISING);
  attachInterrupt(digitalPinToInterrupt(SYNC_IN_PIN), isr_lfo_sync, RISING);

  // --- Button (active-low with pull-up) ---
  button.attach(BUTTON_PIN, INPUT_PULLUP);
  button.interval(5);
  button.setPressedState(LOW);

  // --- WS2812B ---
  led.begin();
  led.setBrightness(120);
  updateLedPage();

  // --- Initialize parameters to defaults ---
  // Grain (Red): Position=center, Density=right (straight)
  params[0] = {0.5f, 0.8f};
  // Tone (Orange): Size=medium, Shape=Hann
  params[1] = {0.3f, 0.0f};
  // Mix (Yellow): Wet/Dry=0.5, Feedback=0
  params[2] = {0.5f, 0.0f};
  // LFO (Green): Shape+Speed=0.2, Strength=0
  params[3] = {0.2f, 0.0f};
  // Reverb (Blue): Mix=0, Size=0.5
  params[4] = {0.0f, 0.5f};

  // --- Lock pots on boot (will pick up from ISR-populated globals) ---
  ps[0] = {0.5f, true, 0.5f};
  ps[1] = {0.5f, true, 0.5f};

  // --- Initialize grain engine ---
  initHannLUT();
  memset(grainBuffer, 0, sizeof(grainBuffer));
  for (int i = 0; i < MAX_GRAINS; i++) grains_pool[i].active = false;

  // --- Initialize reverb ---
  initReverb();

  Serial.print(F("Ready. User samples: "));
  Serial.println(NUM_USER_SAMPLES);
}

void loop() {
  uint32_t now = millis();

  // ── Button Handling ──────────────────────────────────────────────────────
  button.update();

  if (button.pressed()) {
    btnPressStart = now;
    btnLongHandled = false;
    btnMedHandled = false;
  }

  if (button.isPressed()) {
    uint32_t held = now - btnPressStart;
    if (held >= 3000 && !btnLongHandled) {
      btnLongHandled = true;
      led.setPixelColor(0, 0xFFFFFF); // White = Synth Mode Toggle Ready
      led.show();
    } else if (held >= 1000 && !btnMedHandled) {
      btnMedHandled = true;
      led.setPixelColor(0, 0x00FFFF); // Cyan = Freeze Toggle Ready
      led.show();
    }
  }

  if (button.released()) {
    uint32_t held = now - btnPressStart;
    
    if (held >= 3000) {
      // --- 3-second hold: Mode toggle ---
      synthMode = !synthMode;
      if (synthMode) {
        if (freezeMode) {
          Serial.println(F("Saving frozen buffer to Flash..."));
          File f = LittleFS.open("/frozen.raw", "w");
          if (f) {
            f.write((uint8_t*)grainBuffer, sizeof(grainBuffer));
            f.close();
            Serial.println(F("Saved successfully."));
          }
        }
        loadSample(currentSample);  // Fill buffer with selected sample
      } else {
        freezeMode = false;  // Unfreeze when returning to effect mode
        memset(grainBuffer, 0, sizeof(grainBuffer));
        grainWritePos = 0;
        synthBufLen = GRAIN_BUF_SAMPLES;
      }
      Serial.print(F("Mode: "));
      Serial.println(synthMode ? F("Synth (B)") : F("Effect (A)"));
    } 
    else if (held >= 1000) {
      // --- 1-second hold: Freeze toggle ---
      if (!synthMode) {
        freezeMode = !freezeMode;
        Serial.println(freezeMode ? F("Freeze ON") : F("Freeze OFF"));
      }
    } 
    else {
      // --- Short press: Page cycle ---
      currentPage = (currentPage + 1) % NUM_PAGES;
      // Lock pots to prevent parameter jump (read from ISR globals)
      float raw0 = (float)global_a0_val / 4095.0f;
      float raw1 = (float)global_a1_val / 4095.0f;
      ps[0] = {raw0, true, raw0};
      ps[1] = {raw1, true, raw1};
      Serial.print(F("Page: "));
      Serial.println(currentPage);
    }
    // Reset state and restore LED color
    btnPressStart = 0;
    btnLongHandled = false;
    btnMedHandled = false;
    updateLedPage();
  }

  // ── Pot Reading (control rate, ~every 5ms) ───────────────────────────────
  static uint32_t potTimer = 0;
  if ((now - potTimer) > 5) {
    // Read from ISR-populated globals (never call analogRead on Core 0)
    float raw0 = (float)global_a0_val / 4095.0f;
    float raw1 = (float)global_a1_val / 4095.0f;

    checkPickup(0, raw0, params[currentPage].p1);
    checkPickup(1, raw1, params[currentPage].p2);

    // --- Synth mode: sample select from Yellow P1 ---
    if (synthMode) {
      int totalSamples = totalSampleCount();
      int newSample = (int)(params[2].p1 * ((float)totalSamples - 0.01f));
      if (newSample >= totalSamples) newSample = totalSamples - 1;
      if (newSample != currentSample) {
        currentSample = newSample;
        loadSample(currentSample);
      }
    }

    // --- Feedback from Yellow P2 (effect mode only) ---
    if (!synthMode) {
      feedbackAmt = params[2].p2;
    }

    // --- Density from Red P2 (bipolar: center=0, both directions increase) ---
    float densP2 = params[0].p2;
    float distFromCenter = fabsf(densP2 - 0.5f);  // 0 at center, 0.5 at extremes
    
    densityIsJittered = (densP2 > 0.55f);  // Right side is jittered

    if (distFromCenter < 0.03f) {
      densityPeriod = 0;  // Dead zone at center = no internal triggering
    } else {
      // Map distance from center to density using a musical exponential curve.
      // 1000ms (1Hz) at the center -> 10ms (100Hz) at the extremes.
      // t goes from 0.0 to 1.0
      float t = (distFromCenter - 0.03f) / 0.47f;  // normalize to 0..1
      if (t > 1.0f) t = 1.0f;
      float densityMs = 1000.0f * powf(0.01f, t);
      densityPeriod = (uint32_t)(densityMs * (SAMPLE_RATE / 1000.0f));
      if (densityPeriod < 220) densityPeriod = 220;
    }

    // --- Reverb params from Blue page ---
    rev_mix = params[4].p1;
    rev_room_size = 0.3f + params[4].p2 * 0.65f;  // 0.3..0.95
    rev_damp = 0.15f + (1.0f - params[4].p2) * 0.35f;  // More damp at small sizes

    // --- LFO Update ---
    // Green P1: LFO Shape+Speed (0=slow tri, 0.5=fast tri, 1.0=fast random)
    float lfoP1 = params[3].p1;
    float lfoHz;

    // If synced to IN2 clock, use that tempo
    if (lfoSyncActive && lfoSyncPeriodUs > 0) {
      // Check for timeout (no clock for >3 seconds)
      if ((micros() - lfoSyncLastUs) > 3000000) {
        lfoSyncActive = false;
      } else {
        lfoHz = 1000000.0f / (float)lfoSyncPeriodUs;
      }
    }
    if (!lfoSyncActive) {
      lfoHz = 0.05f + lfoP1 * lfoP1 * 19.95f;
    }
    float lfoInc = lfoHz * 0.005f;  // dt=5ms

    // LFO shape: bottom half = triangle, top half morphs to random
    float shapeParam = (lfoP1 > 0.5f) ? (lfoP1 - 0.5f) * 2.0f : 0.0f;

    // Advance LFO phase
    lfoPrevPhase = lfoPhase;
    lfoPhase += lfoInc;
    if (lfoPhase >= 1.0f) lfoPhase -= 1.0f;

    // Triangle output
    float triOut = lfoTriangle(lfoPhase);

    // S&H Random: generate new random value on phase wrap
    bool phaseWrapped = (lfoPhase < lfoPrevPhase);
    if (phaseWrapped) {
      lfoRandHeld = lfoRandTarget;
      lfoRandTarget = (fast_randf() * 2.0f) - 1.0f;  // -1..+1
    }

    // Green P2: LFO Strength (modulation depth)
    lfoStrength = params[3].p2;
    lfoOutput = triOut * (1.0f - shapeParam) + lfoRandHeld * shapeParam;

    potTimer = now;
  }

  // ── LED: Contextual Feedback ───────────────────────────────────────────
  if (ledTrigReq) {
    // Only show grain triggers on Grain(0) and Tone(1) pages
    if (currentPage == 0 || currentPage == 1) {
      if (!ledTrigOn) {
        // Subtle trigger indication: "blink dim" instead of blinding flash
        led.setBrightness(15);
        led.setPixelColor(0, PAGE_COLORS[currentPage]);
        led.show();
        ledTrigOn = true;
        ledTrigOffAt = now + 25; // extremely fast blink
      }
    }
    ledTrigReq = false; // Always clear so they don't queue
  } 
  
  if (ledTrigOn && now >= ledTrigOffAt) {
    ledTrigOn = false;
    updateLedDynamic();
  } else if (!ledTrigOn) {
    static uint32_t ledTimer = 0;
    if ((now - ledTimer) > 30) {
      updateLedDynamic();
      ledTimer = now;
    }
  }
}

// ═════════════════════════════════════════════════════════════════════════════
//  UTILITY FUNCTIONS
// ═════════════════════════════════════════════════════════════════════════════

void updateLedPage() {
  updateLedDynamic();
}

void updateLedDynamic() {
  if (currentPage == 3) {
    // Green (LFO) Page: Pulse brightness with LFO scaled by LFO Strength
    float pulse = lfoOutput * lfoStrength;
    float bright = 100.0f + pulse * 60.0f;  // 40..160
    if (bright < 40.0f) bright = 40.0f;
    if (bright > 160.0f) bright = 160.0f;
    led.setBrightness((uint8_t)bright);
  } else {
    // Solid brightness for other pages
    led.setBrightness(120);
  }
  led.setPixelColor(0, PAGE_COLORS[currentPage]);
  led.show();
}

void checkPickup(int idx, float current, float &param) {
  if (ps[idx].locked) {
    if (fabsf(current - ps[idx].locked_val) > 0.05f) {
      ps[idx].locked = false;
      param = current;
      ps[idx].smoothed = current;  // Store last accepted value
    }
  } else {
    // Use snappy hysteresis (±0.005) instead of sluggish EMA smoothing
    if (fabsf(current - ps[idx].smoothed) > 0.005f) {
      ps[idx].smoothed = current;
      param = current;
    }
  }
}
