/*
  DRUMS 2.0 - State-of-the-Art Generative Drum Synthesizer for RP2350
  Designed for WGD Melon (HAGIWO MOD 2 based)

  • Dual-Core Architecture (RP2350 @ 250 MHz):
      - Core 0: UI, Buttons, Potentiometer pickup, EEPROM save, NeoPixel LED, Grids sequencer
      - Core 1: Dedicated 44.1 kHz DSP audio ISR, physical/circuit modeling & 4-point Hermite sampler
  • 15 Factory Kits (Synthesized, Sampled, Modal, FM, Toms, 303 Bassline, Ext Audio) + Optional User Kit
  • State-of-the-Art Drum Synthesis:
      - Bridged-T Kick circuit with dual-slope pitch envelope & velocity-coupled saturation
      - Coupled dual-membrane Snare with dual-envelope snappy pink wire modeling
      - Roland TR-808 Schmitt-trigger 6-oscillator inharmonic cluster & physical waveguide cymbal
      - Closed/Open Hihat choking (smooth 2ms micro-fade)
      - Phase-Modulation FM Percussion with operator feedback
      - Analog Toms with dynamic downward pitch glide
      - TB-303 Virtual Analog Bassline with diode-ladder saturation & accent bite
  • 4-Point Cubic Hermite Spline interpolation for all sampled kits
  • Master Bus: Tape Delay with analog pitch slew, 44.1kHz Freeverb, SSL Glue Compressor, DJ Filter, 
    1st-order Sigma-Delta Noise Shaper + TPDF Dither

  -- Pin Assignment ---
  POT1     A0 (GPIO 26)     Parameter 1 (Pickup logic enabled)
  POT2     A1 (GPIO 27)     Parameter 2 (Pickup logic enabled)
  POT3/CV  A2 (GPIO 28)     Parameter 3 (Extracted via interleaved dual-domain ADC) & Trigger 3 (Hihat) / 303 CV / Ext Audio In
  IN1      GPIO 7           Trigger 1 (Kick) / Grids External Clock
  IN2      GPIO 0           Trigger 2 (Snare) / Grids Quantized Fill
  BUTTON   GPIO 6           Navigation (Short=Next, Med=Prev, Long=Toggle Grids)
  OUT      GPIO 1           10-bit PWM Audio Out (PWM Slice 0B) @ 44.1 kHz, 244 kHz carrier
  TIMER    GPIO 2           PWM Slice 1 for 44.1 kHz IRQ timebase
  LED      GPIO 5           WS2812B RGB NeoPixel

  CC0 1.0 Universal (CC0 1.0) Public Domain Dedication
*/

#include <Arduino.h>
#include "hardware/pwm.h"
#include "hardware/irq.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "hardware/adc.h"
#include <EEPROM.h>
#include <Adafruit_NeoPixel.h>

#include "dsp_math.h"
#include "drum_voices.h"
#include "drum_sampler.h"
#include "master_fx.h"
#include "grids_seq.h"

// ═════════════════════════════════════════════════════════════════════════════
//  HARDWARE & GLOBAL CONFIGURATION
// ═════════════════════════════════════════════════════════════════════════════
#define LED_PIN     5
#define LED_COUNT   1
Adafruit_NeoPixel led(LED_COUNT, LED_PIN, NEO_GRB + NEO_KHZ800);

// Hardware Pins
constexpr uint PIN_AUDIO_OUT = 1;
constexpr uint PIN_IRQ_TIME  = 2;
constexpr uint PIN_TRIG_IN1  = 7;
constexpr uint PIN_TRIG_IN2  = 0;
constexpr uint PIN_CV_A2     = 28;
constexpr uint PIN_BUTTON    = 6;

// PWM Slice numbers
uint sliceAudio;
uint sliceIRQ;

// ADC Shared Globals (Exclusively sampled by Core 1 ISR, read by Core 0)
volatile uint16_t global_a0_val = 2048;
volatile uint16_t global_a1_val = 2048;
volatile uint16_t global_a2_val = 2048;

// Shared Parameter Struct
struct DrumParams { float p1; float p2; float p3; };
DrumParams params[8]; // 8 UI pages
int currentPage = 0;

struct PotState { float locked_val; bool locked; };
PotState ps[3];

// Core 0 / Core 1 Shared State
volatile int current_kit = 2; // 0=808, 1=909, 2=Realistic, 3..9=Samples, 10=Bells, 11=FM, 12=Toms, 13=303, 14=ExtAudio
volatile bool is_grids_mode = false;

// Inter-Core Trigger Flags (dispatched by Core 0, consumed by Core 1)
volatile bool req_trig_kick   = false;
volatile bool req_trig_snare  = false;
volatile bool req_trig_hihat  = false;
volatile float req_vel_kick   = 1.0f;
volatile float req_vel_snare  = 1.0f;
volatile float req_vel_hihat  = 1.0f;

// 303 Bassline trigger state
volatile bool  req_trig_bass   = false;
volatile float req_bass_hz     = 55.0f;
volatile bool  req_bass_accent = false;
volatile bool  req_bass_slide  = false;
volatile bool  req_bass_tie    = false;

// LED Flash Request
volatile bool ledTrigReq = false;
bool ledTrigOn = false;
uint32_t ledTrigOffAt = 0;
uint32_t kit_color_timer = 0;

// Grids Sequencer Instance
GridsSequencer grids;

// DSP Engine Instances (Owned by Core 1)
KickVoice   kick_synth;
SnareVoice  snare_synth;
HihatVoice  hihat_synth;
BellVoice   bell_synth;
FMVoice     fm_synth;
TomVoice    tom_synth;
BassVoice   bass_synth;
IndustrialVoice industrial_synth;
DrumSampler sampler;
MasterBusFX master_fx;

// Ext Audio DC & Noise Gate state
DCBlocker ext_dc_blocker;
OnePoleLP ext_gate_smoother;
float ext_ma[4] = {0};
int ext_ma_idx = 0;

// Auto-Save
uint32_t last_param_change_time = 0;
bool needs_save = false;

// ═════════════════════════════════════════════════════════════════════════════
//  CORE 1: DEDICATED 44.1 kHz DSP ENGINE
// ═════════════════════════════════════════════════════════════════════════════

void on_pwm_wrap() {
    pwm_clear_irq(sliceIRQ);

    // ── 1. Hardware ADC Sampling & Dual-Domain Pot3 / Trigger Extraction ──
    static uint16_t adc_sample_phase = 0;
    static uint16_t raw_a2 = 2048;
    static float pot3_baseline = -1.0f;
    static uint16_t raw_a2_prev = 2048;
    static bool trig3_armed = true;
    static uint16_t trig3_holdoff = 0;
    static uint16_t trig3_stuck = 0;
    static int last_kit_seen = -1;

    if (current_kit == 15) {
        // Kit 15: External Audio DSP (Direct 44.1 kHz sampling on A2)
        raw_a2 = adc_read();
        global_a2_val = raw_a2;

        adc_sample_phase++;
        if (adc_sample_phase == 100) {
            adc_select_input(0); adc_read(); global_a0_val = adc_read();
            adc_select_input(2); adc_read(); // Return to A2 immediately
        } else if (adc_sample_phase == 200) {
            adc_select_input(1); adc_read(); global_a1_val = adc_read();
            adc_select_input(2); adc_read(); // Return to A2 immediately
            adc_sample_phase = 0;
        }
    } else if (current_kit == 14 && !is_grids_mode) {
        // Kit 14 (303 Bassline in CV mode): A2 acts as pitch CV (knob + 1V/Oct CV combined)
        adc_sample_phase++;
        if ((adc_sample_phase & 1) == 0) {
            adc_select_input(2);
            raw_a2 = adc_read();
            global_a2_val = (raw_a2 <= 4095) ? (4095 - raw_a2) : 0;
        } else if ((adc_sample_phase & 3) == 1) {
            adc_select_input(0);
            global_a0_val = adc_read();
        } else {
            adc_select_input(1);
            global_a1_val = adc_read();
        }
    } else {
        // Standard Drum & Grids Kits (0..13, 14 in Grids, 16):
        // Interleaved Dual-Domain Sampling (22.05 kHz A2, 11.025 kHz A0/A1)
        adc_sample_phase++;
        if ((adc_sample_phase & 1) == 0) {
            // Even wraps: Sample A2 (Pin 28)
            adc_select_input(2);
            raw_a2 = adc_read();

            if (is_grids_mode) {
                // ═════════════════════════════════════════════════════════════
                //  GRIDS MODE: FULL 3-KNOB ENGINE (A2 is 100% Dedicated to POT 3)
                // ═════════════════════════════════════════════════════════════
                // IN 1 = Master Clock, IN 2 = Fill. No triggers on A2!
                // Smooth tracking with 1-pole filter (tau ~ 2.3ms)
                if (pot3_baseline < 0.0f) pot3_baseline = (float)raw_a2;
                pot3_baseline += ((float)raw_a2 - pot3_baseline) * 0.025f;

                // Map pot3_baseline to non-inverted global_a2_val (0..4095)
                // MOD2 physical range: CCW ~ 3950..4095, CW ~ 600..700
                float norm3 = (3980.0f - pot3_baseline) * (4095.0f / 3300.0f);
                if (norm3 < 0.0f) norm3 = 0.0f;
                if (norm3 > 4095.0f) norm3 = 4095.0f;
                global_a2_val = (uint16_t)norm3;
            } else {
                // ═════════════════════════════════════════════════════════════
                //  TRIGGER MODE: 3 DEDICATED EURORACK TRIGGERS + 2 KNOBS
                // ═════════════════════════════════════════════════════════════
                // IN 1 = Kick, IN 2 = Snare, A2 = Dedicated Hihat Trigger
                // Pot 3 is parked. Heavy Schmitt hysteresis comparator on A2.
                if (pot3_baseline < 0.0f || current_kit != last_kit_seen) {
                    pot3_baseline = (float)raw_a2;
                    raw_a2_prev = raw_a2;
                    last_kit_seen = current_kit;
                    trig3_armed = true;
                    trig3_holdoff = 0;
                }

                // Slow baseline tracking when quiet / not triggered
                if (raw_a2 > 1500) {
                    pot3_baseline += ((float)raw_a2 - pot3_baseline) * 0.005f;
                }

                int drop_step = (int)raw_a2_prev - (int)raw_a2;

                if (trig3_armed) {
                    // Trigger condition:
                    // 1) Fast negative edge > 150 counts in 45us
                    // 2) Voltage drops at least 600 counts below resting baseline
                    if (drop_step > 150 && raw_a2 < (uint16_t)(pot3_baseline - 600.0f)) {
                        trig3_armed = false;
                        trig3_holdoff = 550; // 25ms refractory lockout @ 22kHz

                        float drop_depth = pot3_baseline - (float)raw_a2;
                        float trig_vel = 0.70f + constrain((drop_depth - 600.0f) * (0.65f / 1800.0f), 0.0f, 0.65f);

                        req_vel_hihat = trig_vel;
                        req_trig_hihat = true;
                        ledTrigReq = true;
                    }
                } else {
                    if (trig3_holdoff > 0) trig3_holdoff--;

                    // Re-arm requires voltage to rise back to within 200 counts of resting baseline
                    // (Creating a massive > 400 count / > 0.35V hysteresis band!)
                    if (trig3_holdoff == 0 && (float)raw_a2 >= (pot3_baseline - 200.0f)) {
                        trig3_armed = true;
                    }
                }
            }
            raw_a2_prev = raw_a2;
        } else if ((adc_sample_phase & 3) == 1) {
            // Odd wrap 1: Sample A0 (Pot 1)
            adc_select_input(0);
            global_a0_val = adc_read();
        } else {
            // Odd wrap 3: Sample A1 (Pot 2)
            adc_select_input(1);
            global_a1_val = adc_read();
        }
    }

    // ── 2. Handle Voice Triggers (Atomic Check & Clear) ──
    int kit = current_kit;

    if (req_trig_kick) {
        req_trig_kick = false;
        master_fx.trigger_sidechain_duck(); // Instant sidechain pump on ANY kick!
        float vel = req_vel_kick;
        if (kit <= 2) {
            kick_synth.trigger(vel, kit);
        } else if ((kit >= 3 && kit <= 9) || kit == 16) {
            sampler.trigger_kick(kit, vel, params[0].p1, params[0].p2, params[0].p3);
        } else if (kit == 10) {
            industrial_synth.trigger(0, vel);
        } else if (kit == 11) {
            bell_synth.trigger(0, vel);
        } else if (kit == 12) {
            fm_synth.trigger(0, vel);
        } else if (kit == 13) {
            tom_synth.trigger(0, vel);
        }
    }

    if (req_trig_snare) {
        req_trig_snare = false;
        float vel = req_vel_snare;
        if (kit <= 2) {
            snare_synth.trigger(vel, kit);
        } else if ((kit >= 3 && kit <= 9) || kit == 16) {
            sampler.trigger_snare(kit, vel, params[1].p1, params[1].p2, params[1].p3);
        } else if (kit == 10) {
            industrial_synth.trigger(1, vel);
        } else if (kit == 11) {
            bell_synth.trigger(1, vel);
        } else if (kit == 12) {
            fm_synth.trigger(1, vel);
        } else if (kit == 13) {
            tom_synth.trigger(1, vel);
        }
    }

    if (req_trig_hihat) {
        req_trig_hihat = false;
        float vel = req_vel_hihat;
        if (kit <= 2) {
            hihat_synth.trigger(vel, kit);
        } else if ((kit >= 3 && kit <= 9) || kit == 16) {
            // Closed hihat triggers choking logic
            sampler.trigger_hihat(kit, vel, params[2].p1, params[2].p2, params[2].p3, true);
        } else if (kit == 10) {
            industrial_synth.trigger(2, vel);
        } else if (kit == 11) {
            bell_synth.trigger(2, vel);
        } else if (kit == 12) {
            fm_synth.trigger(2, vel);
        } else if (kit == 13) {
            tom_synth.trigger(2, vel);
        }
    }

    if (req_trig_bass && kit == 14) {
        req_trig_bass = false;
        bass_synth.trigger(req_bass_hz, req_bass_accent, req_bass_slide, req_bass_tie);
    }

    // ── 3. Audio Synthesis Rendering ──
    float out = 0.0f;

    if (kit == 15) {
        // ── External Audio FX Loop (Kit 15) ──
        float raw = ((float)raw_a2 - 2047.5f) * (1.0f / 2048.0f);
        float dc_clean = ext_dc_blocker.process(raw);

        // 4-point Moving Average filter to eliminate ADC switching noise
        ext_ma[ext_ma_idx] = dc_clean;
        ext_ma_idx = (ext_ma_idx + 1) & 3;
        float filtered = (ext_ma[0] + ext_ma[1] + ext_ma[2] + ext_ma[3]) * 0.25f;

        // Downward Expander / Noise Gate for silent noise floor
        float rect = fabsf(filtered);
        static float gate_env = 0.0f;
        if (rect > gate_env) gate_env += (rect - gate_env) * 0.1f;
        else                 gate_env += (rect - gate_env) * 0.001f;

        if (gate_env < 0.007f) {
            float fade = gate_env * 142.85f;
            filtered *= fade * fade;
        }
        out = filtered;
    }
    else if (kit <= 2) {
        // ── Synthesized Kits (808, 909, Realistic) ──
        out += kick_synth.process(kit);
        out += snare_synth.process(kit);
        out += hihat_synth.process(kit);
    }
    else if ((kit >= 3 && kit <= 9) || kit == 16) {
        // ── Sampled Kits (4-Point Cubic Hermite Engine) ──
        out += sampler.process();
    }
    else if (kit == 10) {
        // ── Synthesized Industrial BIA Drum Engine (Kit 10) ──
        out += industrial_synth.process();
    }
    else if (kit == 11) {
        // ── Modal Bells (Kit 11) ──
        out += bell_synth.process();
    }
    else if (kit == 12) {
        // ── FM Percussion (Kit 12) ──
        out += fm_synth.process();
    }
    else if (kit == 13) {
        // ── Analog Toms (Kit 13) ──
        out += tom_synth.process();
    }
    else if (kit == 14) {
        // ── Virtual Analog 303 Bassline (Kit 14) ──
        float shape = params[0].p2;
        float cutoff = params[1].p1;
        float env_amt = params[1].p2;
        float res = params[1].p3;   // Page 1 Pot 3 = Filter Resonance
        float decay = params[2].p1; // Page 2 Pot 1 = VCA/Filter Decay

        if (!is_grids_mode) {
            // Manual CV pitch tracking
            float cv = (float)global_a2_val;
            float base_pitch = 20.0f + params[0].p1 * 100.0f;
            req_bass_hz = base_pitch * powf(2.0f, (cv / 4095.0f) * 4.0f);
            bass_synth.target_inc = req_bass_hz * INV_FS;
            bass_synth.inc = bass_synth.target_inc;
        }

        out += bass_synth.process(shape, cutoff, env_amt, res, decay);
    }

    // ── 4. Master Bus Effects Processing ──
    uint16_t pwm_val = master_fx.process(out, params[5].p1, kit == 15);

    // ── 5. PWM Output ──
    pwm_set_chan_level(sliceAudio, PWM_CHAN_B, pwm_val);
}

void setup1() {
    delay(50); // Allow Core 0 to complete pin assignments

    // Audio Output PWM (GPIO 1)
    pinMode(PIN_AUDIO_OUT, OUTPUT);
    gpio_set_function(PIN_AUDIO_OUT, GPIO_FUNC_PWM);
    sliceAudio = pwm_gpio_to_slice_num(PIN_AUDIO_OUT);
    pwm_set_clkdiv(sliceAudio, 1.0f);
    pwm_set_wrap(sliceAudio, 1023); // 10-bit PWM, ~244.14 kHz carrier @ 250MHz sys clock
    pwm_set_enabled(sliceAudio, true);

    // Timer Slice for 44.1 kHz IRQ (GPIO 2)
    pinMode(PIN_IRQ_TIME, OUTPUT);
    gpio_set_function(PIN_IRQ_TIME, GPIO_FUNC_PWM);
    sliceIRQ = pwm_gpio_to_slice_num(PIN_IRQ_TIME);
    pwm_set_clkdiv(sliceIRQ, 1.0f);
    pwm_set_wrap(sliceIRQ, 5668); // 250,000,000 / 5669 = 44,100.017 Hz
    pwm_set_enabled(sliceIRQ, true);
    pwm_clear_irq(sliceIRQ);
    pwm_set_irq_enabled(sliceIRQ, true);

    // Attach exclusive interrupt on Core 1
    irq_set_exclusive_handler(PWM_IRQ_WRAP, on_pwm_wrap);
    irq_set_enabled(PWM_IRQ_WRAP, true);

    // Initialize ADC hardware exclusively on Core 1 (Pots A0, A1, and A2/CV)
    adc_init();
    adc_gpio_init(26); // A0 (Pot 1)
    adc_gpio_init(27); // A1 (Pot 2)
    adc_gpio_init(PIN_CV_A2); // A2 (Pot 3 + CV In)
    adc_select_input(2);

    // Initialize DSP Modules
    hihat_synth.init();
    master_fx.init();
}

void loop1() {
    tight_loop_contents(); // Core 1 is purely interrupt-driven
}

// ═════════════════════════════════════════════════════════════════════════════
//  CORE 0: UI, BUTTONS, PICKUP LOGIC, GRIDS SEQUENCER, LED, PERSISTENCE
// ═════════════════════════════════════════════════════════════════════════════

void trigger_kick_voice(float vel) {
    req_vel_kick = vel;
    req_trig_kick = true;
    ledTrigReq = true;
}

void trigger_snare_voice(float vel) {
    req_vel_snare = vel;
    req_trig_snare = true;
    ledTrigReq = true;
}

void trigger_hihat_voice(float vel) {
    req_vel_hihat = vel;
    req_trig_hihat = true;
    ledTrigReq = true;
}

void advanceGrids() {
    uint32_t now = millis();
    grids.on_clock_pulse(now);

    int kit = current_kit;
    float x = params[7].p1; // Pattern Style
    float y = params[7].p2; // Pattern Density

    if (grids.fill_steps > 0) {
        y = 1.0f; // Force maximum density for fill
        grids.fill_steps--;
    }

    if (kit == 14) {
        // ── Expressive 303 Generative Bassline ──
        float chaos = params[7].p3; // Pot 3: Humanize / Slide / Accent Chaos
        float thresh = 0.99f - (y * 0.95f);
        float k_prob = get_grids_prob(k_map, x, grids.step);
        float s_prob = get_grids_prob(s_map, x, grids.step);
        float h_prob = get_grids_prob(h_map, x, grids.step);

        static bool prev_active = false;
        bool note_active = (k_prob > thresh);
        if (!note_active && chaos > 0.50f && (rand() % 100) < (int)((chaos - 0.50f) * 45.0f)) {
            note_active = true; // Probabilistic note fill
        }

        if (note_active) {
            bool is_tie = (prev_active && (s_prob > 0.5f || (chaos > 0.35f && (rand() % 100) < 25)));
            bool is_slide = (s_prob > 0.70f || (chaos > 0.40f && (rand() % 100) < (int)(chaos * 40.0f)));
            bool is_accent = (h_prob > 0.82f || (chaos > 0.30f && (rand() % 100) < (int)(chaos * 35.0f)));

            int scale_idx = (int)(x * 3.99f);
            int note_idx  = (int)(h_prob * 6.99f);
            int note = scales[scale_idx][note_idx];

            if (h_prob > 0.70f || (chaos > 0.65f && (rand() % 100) < 30)) note += 12;
            else if (h_prob < 0.28f && x > 0.45f) note -= 12;

            float base_pitch = 30.0f + params[0].p1 * 40.0f;
            req_bass_hz = base_pitch * powf(1.059463094f, (float)note);
            req_bass_accent = is_accent;
            req_bass_slide = is_slide;
            req_bass_tie = is_tie;
            req_trig_bass = true;
            prev_active = true;
            ledTrigReq = true;
        } else {
            prev_active = false;
        }
    } else {
        // ── Standard Grids Drum Patterns: Humanize, Ghost Notes & Generative Fills ──
        float chaos = params[7].p3; // Pot 3: Humanize (0..0.35) -> Ghost Notes (0.35..0.70) -> Turnaround Fills (0.70..1.0)
        float thresh = 0.99f - (y * 0.98f);
        int step = grids.step;

        float k_p = get_grids_prob(k_map, x, step);
        float s_p = get_grids_prob(s_map, x, step);
        float h_p = get_grids_prob(h_map, x, step);

        // Turnaround fill zone (steps 12..15, beat 4 of measure)
        bool is_turnaround = (step >= 12);
        float fill_boost = (is_turnaround && chaos > 0.55f) ? (chaos - 0.55f) * 1.8f : 0.0f;

        // 1. Kick Trigger
        bool k_hit = (k_p > thresh && k_p > 0.01f);
        if (!k_hit && chaos > 0.75f && (rand() % 100) < (int)((chaos - 0.75f) * 55.0f)) {
            k_hit = true; // Off-beat syncopated kick hit
        }
        if (k_hit) {
            float vel = (k_p > 0.85f) ? 1.20f : ((k_p > 0.40f) ? 0.85f : 0.60f);
            if (chaos > 0.05f) vel += ((rand() % 200) - 100) * 0.0025f * chaos;
            trigger_kick_voice(constrain(vel, 0.40f, 1.35f));
        }

        // 2. Snare Trigger & Ghost Fills
        bool s_hit = (s_p > thresh && s_p > 0.01f);
        bool s_ghost = false;
        if (!s_hit) {
            if (fill_boost > 0.1f && (rand() % 100) < (int)(fill_boost * 75.0f)) {
                s_hit = true; // Snare roll / fill on turnaround!
            } else if (chaos > 0.30f && (step == 3 || step == 7 || step == 11 || step == 15) && (rand() % 100) < (int)(chaos * 45.0f)) {
                s_ghost = true; // Off-beat ghost snare
            }
        }
        if (s_hit || s_ghost) {
            float vel;
            if (s_ghost) {
                vel = 0.38f + (rand() % 120) * 0.001f; // Delicate human ghost note
            } else {
                vel = (s_p > 0.85f) ? 1.20f : ((s_p > 0.40f) ? 0.85f : 0.60f);
                if (chaos > 0.05f) vel += ((rand() % 200) - 100) * 0.0025f * chaos;
            }
            trigger_snare_voice(constrain(vel, 0.35f, 1.35f));
        }

        // 3. Hihat Trigger & Ratchet Fills
        bool h_hit = (h_p > thresh && h_p > 0.01f);
        if (!h_hit) {
            if (fill_boost > 0.2f && (rand() % 100) < (int)(fill_boost * 80.0f)) {
                h_hit = true; // Fast turnaround hihat sizzle roll
            } else if (chaos > 0.25f && (rand() % 100) < (int)(chaos * 35.0f)) {
                h_hit = true; // Random hihat shuffle tap
            }
        }
        if (h_hit) {
            float vel = (h_p > 0.85f) ? 1.15f : ((h_p > 0.40f) ? 0.80f : 0.50f);
            if (chaos > 0.05f) vel += ((rand() % 200) - 100) * 0.0025f * chaos;
            trigger_hihat_voice(constrain(vel, 0.35f, 1.30f));
        }
    }
}

// ── External Interrupt Handlers ──
void isr_gpio7() {
    if (current_kit == 15) {
        // In Ext Audio mode: Tap sync for Tape Delay
        uint32_t now = millis();
        if (grids.last_clock_time > 0) {
            uint32_t diff = now - grids.last_clock_time;
            if (grids.clock_period_ms == 0) grids.clock_period_ms = diff;
            else grids.clock_period_ms = (grids.clock_period_ms * 3 + diff) / 4;
        }
        grids.last_clock_time = now;
        return;
    }
    if (is_grids_mode) advanceGrids();
    else trigger_kick_voice(0.85f + (rand() % 150) / 1000.0f);
}

void isr_gpio0() {
    if (current_kit == 15) return;
    if (is_grids_mode) grids.trigger_fill();
    else trigger_snare_voice(0.85f + (rand() % 150) / 1000.0f);
}

// ── Potentiometer Pickup Logic ──
void checkPickup(int idx, float current, float &param) {
    if (ps[idx].locked) {
        if (fabsf(current - ps[idx].locked_val) > 0.05f) {
            ps[idx].locked = false;
            if (fabsf(current - param) > 0.005f) {
                param = current;
                last_param_change_time = millis();
                needs_save = true;
            }
        }
    } else {
        if (fabsf(current - param) > 0.005f) {
            param = current;
            last_param_change_time = millis();
            needs_save = true;
        }
    }
}

// ── LED Status Display ──
void updatePageLED() {
    if (ledTrigOn) return;

    if      (currentPage == 0) led.setPixelColor(0, led.Color(255, 0, 0));   // Red: Kick
    else if (currentPage == 1) led.setPixelColor(0, led.Color(255, 120, 0)); // Orange: Snare
    else if (currentPage == 2) led.setPixelColor(0, led.Color(255, 255, 0)); // Yellow: Hihat
    else if (currentPage == 3) led.setPixelColor(0, led.Color(0, 255, 255)); // Cyan: Delay
    else if (currentPage == 4) led.setPixelColor(0, led.Color(0, 255, 0));   // Green: Reverb
    else if (currentPage == 5) led.setPixelColor(0, led.Color(0, 0, 255));   // Blue: Master DJ
    else if (currentPage == 6) {
        // Kit Config: Preview kit color while turning knob
        if (kit_color_timer > 0 && (millis() - kit_color_timer < 650)) {
            switch (current_kit) {
                case 0:  led.setPixelColor(0, led.Color(255, 0, 0)); break;     // 808
                case 1:  led.setPixelColor(0, led.Color(255, 100, 0)); break;   // 909
                case 2:  led.setPixelColor(0, led.Color(255, 255, 0)); break;   // Realistic
                case 3:  led.setPixelColor(0, led.Color(150, 255, 0)); break;   // TR-808 (s)
                case 4:  led.setPixelColor(0, led.Color(0, 255, 0)); break;     // TR-909 (s)
                case 5:  led.setPixelColor(0, led.Color(0, 255, 150)); break;   // TR-606 (s)
                case 6:  led.setPixelColor(0, led.Color(0, 255, 255)); break;   // LinnDrum
                case 7:  led.setPixelColor(0, led.Color(0, 100, 255)); break;   // Simmons SDS-V
                case 8:  led.setPixelColor(0, led.Color(0, 0, 255)); break;     // Rock
                case 9:  led.setPixelColor(0, led.Color(100, 0, 255)); break;   // Grit
                case 10: led.setPixelColor(0, led.Color(220, 0, 80)); break;    // Industrial BIA (Crimson)
                case 11: led.setPixelColor(0, led.Color(200, 0, 255)); break;   // Modal Bells
                case 12: led.setPixelColor(0, led.Color(255, 0, 255)); break;   // FM Percussion
                case 13: led.setPixelColor(0, led.Color(255, 0, 100)); break;   // Analog Toms
                case 14: led.setPixelColor(0, led.Color(255, 255, 255)); break; // 303 Bassline
                case 15: led.setPixelColor(0, led.Color(255, 80, 0)); break;    // Ext Audio FX
                case 16: led.setPixelColor(0, led.Color(200, 200, 220)); break; // User Kit
                default: led.setPixelColor(0, led.Color(160, 0, 255)); break;
            }
        } else {
            led.setPixelColor(0, led.Color(160, 0, 255)); // Standard Kit Page Purple
        }
    }
    else if (currentPage == 7) led.setPixelColor(0, led.Color(200, 220, 255)); // Ice White: Grids
    else led.setPixelColor(0, led.Color(40, 40, 40));
    led.show();
}

void updateSynthesisParams() {
    int kit = current_kit;

    // Kick & Snare & Hihat synth updates
    if (kit <= 2) {
        kick_synth.update_params(params[0].p1, params[0].p2, params[0].p3, kit);
        snare_synth.update_params(params[1].p1, params[1].p2, params[1].p3, kit);
        hihat_synth.update_params(params[2].p1, params[2].p2, params[2].p3, kit);
    } else if (kit == 10) {
        industrial_synth.update_params(params[0].p1, params[0].p2, params[0].p3,
                                       params[1].p1, params[1].p2, params[1].p3,
                                       params[2].p1, params[2].p2, params[2].p3);
    } else if (kit == 11) {
        bell_synth.update_params(params[0].p1, params[0].p2, params[0].p3,
                                 params[1].p1, params[1].p2, params[1].p3,
                                 params[2].p1, params[2].p2, params[2].p3);
    } else if (kit == 12) {
        fm_synth.update_params(params[0].p1, params[0].p2, params[0].p3,
                               params[1].p1, params[1].p2, params[1].p3,
                               params[2].p1, params[2].p2, params[2].p3);
    } else if (kit == 13) {
        tom_synth.update_params(params[0].p1, params[0].p2, params[0].p3,
                                params[1].p1, params[1].p2, params[1].p3,
                                params[2].p1, params[2].p2, params[2].p3);
    }

    // Delay & Reverb & Master DJ updates
    bool clock_active = (grids.clock_period_ms > 0 && grids.clock_period_ms < 2000 && (millis() - grids.last_clock_time < 2000));
    master_fx.update_delay_params(params[3].p1, params[3].p2, params[3].p3, grids.clock_period_ms, clock_active);
    master_fx.update_reverb_params(params[4].p1, params[4].p2, params[4].p3);
    master_fx.update_dj_params(params[5].p1, params[5].p2, params[5].p3);

    // Kit Selection from Page 6
    static int last_kit = -1;
    float kv = params[6].p1;
    int max_kits = HAS_USER_KIT ? 17 : 16;
    int raw_kit = (int)(kv * (max_kits - 0.001f));

    if (HAS_USER_KIT && raw_kit >= 15) {
        if (raw_kit == 15) current_kit = 16; // User Kit
        else current_kit = 15;               // Ext Audio
    } else {
        current_kit = raw_kit;
    }

    if (current_kit != last_kit) {
        // Clear voice envelopes on switch to prevent hanging tails
        kick_synth.reset();
        snare_synth.reset();
        hihat_synth.reset();
        sampler.reset();
        industrial_synth.reset();
        bell_synth.reset();
        fm_synth.reset();
        tom_synth.reset();
        bass_synth.reset();
        last_kit = current_kit;

        kit_color_timer = millis();
        if (currentPage == 6 && !ledTrigOn) updatePageLED();
    }
}

void setup() {
    // Boost voltage & overclock RP2350 to 250 MHz for massive DSP headroom
    vreg_set_voltage(VREG_VOLTAGE_1_20);
    delay(10);
    set_sys_clock_khz(250000, true);

    // Setup Pins
    pinMode(PIN_BUTTON, INPUT_PULLUP);
    pinMode(PIN_TRIG_IN1, INPUT);
    pinMode(PIN_TRIG_IN2, INPUT);

    attachInterrupt(digitalPinToInterrupt(PIN_TRIG_IN1), isr_gpio7, RISING);
    attachInterrupt(digitalPinToInterrupt(PIN_TRIG_IN2), isr_gpio0, RISING);

    // Load parameters from EEPROM
    EEPROM.begin(256);
    for (int i = 0; i < 8; i++) {
        EEPROM.get(i * sizeof(DrumParams), params[i]);
    }
    uint8_t grids_val;
    EEPROM.get(150, grids_val);
    is_grids_mode = (grids_val == 1);

    for (int i = 0; i < 8; i++) {
        if (isnan(params[i].p1) || params[i].p1 < 0.0f || params[i].p1 > 1.0f) params[i].p1 = 0.5f;
        if (isnan(params[i].p2) || params[i].p2 < 0.0f || params[i].p2 > 1.0f) params[i].p2 = 0.5f;
        if (isnan(params[i].p3) || params[i].p3 < 0.0f || params[i].p3 > 1.0f) params[i].p3 = 0.5f;
    }

    ps[0].locked = false;
    ps[1].locked = false;
    ps[2].locked = false;

    led.begin();
    led.setBrightness(180);
    updatePageLED();

    updateSynthesisParams();
}

void loop() {
    static bool currBtn = HIGH;
    static uint32_t last_debounce = 0;
    static uint32_t btn_press_start = 0;
    static bool btn_long_pressed = false;

    bool rawBtn = digitalRead(PIN_BUTTON);

    // Button Debounce & Gestures
    if (rawBtn != currBtn && (millis() - last_debounce > 20)) {
        currBtn = rawBtn;
        last_debounce = millis();

        if (currBtn == LOW) {
            btn_press_start = millis();
            btn_long_pressed = false;
        } else {
            if (!btn_long_pressed) {
                uint32_t duration = millis() - btn_press_start;

                if (current_kit == 15) {
                    // Ext Audio: only FX pages (3..6)
                    constexpr int fx_pages = 4;
                    constexpr int fx_offset = 3;
                    int rel = currentPage - fx_offset;
                    if (duration > 350) rel = (rel - 1 + fx_pages) % fx_pages;
                    else                rel = (rel + 1) % fx_pages;
                    currentPage = fx_offset + rel;
                } else {
                    int max_pages = is_grids_mode ? 8 : 7;
                    if (duration > 350) currentPage = (currentPage - 1 + max_pages) % max_pages; // Medium press: Prev
                    else                currentPage = (currentPage + 1) % max_pages;             // Short press: Next
                    if (!is_grids_mode && currentPage >= 7) currentPage = 0;
                }

                // Lock pots for smooth pickup
                float p1_curr = global_a0_val * (1.0f / 4095.0f);
                float p2_curr = global_a1_val * (1.0f / 4095.0f);
                ps[0].locked_val = p1_curr; ps[0].locked = true;
                ps[1].locked_val = p2_curr; ps[1].locked = true;
                if (is_grids_mode) {
                    float p3_curr = global_a2_val * (1.0f / 4095.0f);
                    ps[2].locked_val = p3_curr; ps[2].locked = true;
                }

                updatePageLED();
            }
        }
    }

    // Long Press check (Toggle Grids Mode)
    if (currBtn == LOW && !btn_long_pressed && (millis() - btn_press_start > 1000)) {
        btn_long_pressed = true;
        if (current_kit != 15) {
            is_grids_mode = !is_grids_mode;

            if (is_grids_mode) {
                float p3_curr = global_a2_val * (1.0f / 4095.0f);
                ps[2].locked_val = p3_curr; ps[2].locked = true;
            }

            // Save immediately on Grids toggle
            for (int i = 0; i < 8; i++) EEPROM.put(i * sizeof(DrumParams), params[i]);
            EEPROM.put(150, (uint8_t)(is_grids_mode ? 1 : 0));
            EEPROM.commit();
            needs_save = false;

            if (!is_grids_mode && currentPage >= 7) currentPage = 0;

            // White flash confirmation
            for (int i = 0; i < 3; i++) {
                led.setPixelColor(0, led.Color(255, 255, 255)); led.show(); delay(70);
                led.setPixelColor(0, led.Color(0, 0, 0)); led.show(); delay(70);
            }
            updatePageLED();
        }
    }

    // Auto-Save Parameters (5s after last change)
    if (needs_save && (millis() - last_param_change_time > 5000)) {
        for (int i = 0; i < 8; i++) EEPROM.put(i * sizeof(DrumParams), params[i]);
        EEPROM.put(150, (uint8_t)(is_grids_mode ? 1 : 0));
        EEPROM.commit();
        needs_save = false;
    }

    // Sample Pots with Pickup
    float p1_val = global_a0_val * (1.0f / 4095.0f);
    float p2_val = global_a1_val * (1.0f / 4095.0f);
    checkPickup(0, p1_val, params[currentPage].p1);
    checkPickup(1, p2_val, params[currentPage].p2);
    if (is_grids_mode) {
        float p3_val = global_a2_val * (1.0f / 4095.0f);
        checkPickup(2, p3_val, params[currentPage].p3);
    }

    updateSynthesisParams();

    // Trigger LED Flash
    if (ledTrigReq && current_kit != 15) {
        ledTrigReq = false;
        ledTrigOn = true;
        ledTrigOffAt = millis() + 40;
        led.setPixelColor(0, led.Color(60, 60, 60));
        led.show();
    } else if (current_kit == 15) {
        ledTrigReq = false;
    } else if (ledTrigOn && millis() >= ledTrigOffAt) {
        ledTrigOn = false;
        updatePageLED();
    }

    // Restore kit color after preview timer expires
    if (kit_color_timer > 0 && (millis() - kit_color_timer > 650)) {
        kit_color_timer = 0;
        if (currentPage == 6 && !ledTrigOn) updatePageLED();
    }

    delay(10);
}
