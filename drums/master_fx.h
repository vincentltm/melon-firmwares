#pragma once
#include <Arduino.h>
#include <math.h>
#include "dsp_math.h"

// ═════════════════════════════════════════════════════════════════════════════
//  MASTER FX BUS: Tape Delay, Dattorro Plate Reverb, Sidechain Ducking,
//                 SSL Glue Compressor, DJ Filter, Wavefolder & Noise Shaper
// ═════════════════════════════════════════════════════════════════════════════

// Simple Allpass Filter building block for Dattorro Reverb
struct AllpassDelay {
    float* buf = nullptr;
    int size = 0;
    int ptr = 0;
    float coeff = 0.5f;

    inline void init(float* memory, int len, float c) {
        buf = memory;
        size = len;
        ptr = 0;
        coeff = c;
        for (int i = 0; i < size; i++) buf[i] = 0.0f;
    }

    inline float process(float in) {
        float buf_out = buf[ptr];
        float v = in - buf_out * coeff;
        float out = buf_out + v * coeff;
        buf[ptr] = v;
        ptr = (ptr + 1) % size;
        return out;
    }

    inline void reset() {
        for (int i = 0; i < size; i++) buf[i] = 0.0f;
        ptr = 0;
    }
};

struct DelayLine {
    float* buf = nullptr;
    int size = 0;
    int ptr = 0;

    inline void init(float* memory, int len) {
        buf = memory;
        size = len;
        ptr = 0;
        for (int i = 0; i < size; i++) buf[i] = 0.0f;
    }

    inline float read() {
        return buf[ptr];
    }

    inline void write(float in) {
        buf[ptr] = in;
        ptr = (ptr + 1) % size;
    }

    inline void reset() {
        for (int i = 0; i < size; i++) buf[i] = 0.0f;
        ptr = 0;
    }
};

struct MasterBusFX {
    // ── 1. Tape Delay (32k buffer ~ 0.74s @ 44.1kHz) ──
    static constexpr int DELAY_SIZE = 32768;
    float delay_buf[DELAY_SIZE] = {0};
    int delay_ptr = 0;
    float target_delay_samples = 12000.0f;
    float current_delay_samples = 12000.0f;
    float delay_fb = 0.0f;
    float delay_mix = 0.0f;
    float delay_damp = 0.0f;
    float delay_damp_coeff = 0.45f;

    // ── 2. Jon Dattorro Figure-Eight Plate Reverb ──
    // Input diffusers
    float diff_buf1[210];  AllpassDelay diff1;
    float diff_buf2[158];  AllpassDelay diff2;
    float diff_buf3[561];  AllpassDelay diff3;
    float diff_buf4[410];  AllpassDelay diff4;

    // Left Tank
    float ap1_buf[1343];   AllpassDelay tank_ap1;
    float del1_buf[4453];  DelayLine    tank_del1;
    float ap2_buf[3931];   AllpassDelay tank_ap2;
    float del2_buf[3720];  DelayLine    tank_del2;

    // Right Tank
    float ap3_buf[995];    AllpassDelay tank_ap3;
    float del3_buf[4217];  DelayLine    tank_del3;
    float ap4_buf[2664];   AllpassDelay tank_ap4;
    float del4_buf[3163];  DelayLine    tank_del4;

    float tank_lp1 = 0.0f;
    float tank_lp2 = 0.0f;
    float rev_decay = 0.82f;
    float rev_damp = 0.35f;
    float rev_mix = 0.0f;

    // ── 3. Kick-to-FX Sidechain Ducking ──
    float duck_env = 1.0f;

    // ── 4. SSL-Style Master Bus Glue Compressor ──
    float comp_env = 0.0f;
    float comp_thresh = 0.35f;
    float comp_ratio = 4.0f;
    float comp_attack = 0.0f;
    float comp_release = 0.0f;

    // ── 5. Master DJ Filter & Multi-Stage Wavefolder ──
    Resonator dj_filter;
    float master_drive = 1.0f;
    float master_fold = 1.0f;

    // ── 6. DC Blocker & Sigma-Delta Noise Shaper + Dither ──
    DCBlocker dc_blocker;
    float pwm_err = 0.0f;
    uint32_t dither_rng = 54321;

    inline void init() {
        // Fast 5ms attack, 100ms release for punchy bus glue
        comp_attack  = expf(-1.0f / (0.005f * AUDIO_FS));
        comp_release = expf(-1.0f / (0.100f * AUDIO_FS));

        // Initialize Dattorro Reverb Diffusers
        diff1.init(diff_buf1, 210, 0.75f);
        diff2.init(diff_buf2, 158, 0.75f);
        diff3.init(diff_buf3, 561, 0.625f);
        diff4.init(diff_buf4, 410, 0.625f);

        // Initialize Dattorro Reverb Tank
        tank_ap1.init(ap1_buf, 1343, -0.70f);
        tank_del1.init(del1_buf, 4453);
        tank_ap2.init(ap2_buf, 3931, 0.50f);
        tank_del2.init(del2_buf, 3720);

        tank_ap3.init(ap3_buf, 995, -0.70f);
        tank_del3.init(del3_buf, 4217);
        tank_ap4.init(ap4_buf, 2664, 0.50f);
        tank_del4.init(del4_buf, 3163);

        reset();
    }

    inline void reset() {
        for (int i = 0; i < DELAY_SIZE; i++) delay_buf[i] = 0.0f;
        delay_ptr = 0;
        current_delay_samples = target_delay_samples;
        delay_damp = 0.0f;

        diff1.reset(); diff2.reset(); diff3.reset(); diff4.reset();
        tank_ap1.reset(); tank_del1.reset(); tank_ap2.reset(); tank_del2.reset();
        tank_ap3.reset(); tank_del3.reset(); tank_ap4.reset(); tank_del4.reset();

        tank_lp1 = tank_lp2 = 0.0f;
        duck_env = 1.0f;
        comp_env = 0.0f;
        dj_filter.reset();
        dc_blocker.reset();
        pwm_err = 0.0f;
    }

    // Trigger sidechain ducking when kick hits
    inline void trigger_sidechain_duck() {
        duck_env = 0.22f; // Immediately drop wet FX level by ~13 dB
    }

    inline void update_delay_params(float p1, float p2, float p3, uint32_t clock_period_ms, bool clock_active) {
        float d_time;
        if (clock_active && clock_period_ms > 0) {
            int div_idx = (int)(p1 * 6.99f);
            const float mults[7] = { 0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f };
            d_time = (clock_period_ms * mults[div_idx]) / 1000.0f;
        } else {
            d_time = 0.02f + p1 * 0.70f; // 20ms to 720ms
        }
        target_delay_samples = d_time * AUDIO_FS;
        if (target_delay_samples > (float)(DELAY_SIZE - 2)) target_delay_samples = (float)(DELAY_SIZE - 2);

        delay_fb  = p2 * 0.94f;
        delay_mix = p2 * 0.75f;
        delay_damp_coeff = 0.10f + p3 * 0.75f; // P3 = Tape high-cut damping (dark to bright)
    }

    inline void update_reverb_params(float p1, float p2, float p3) {
        // Perceptual exponential decay curve tailored to 280ms Dattorro tank loop:
        // p1 = 0.00 -> 0.00  (~0.15s ultra-tight room from diffusers alone)
        // p1 = 0.25 -> 0.10  (~0.8s punchy drum booth)
        // p1 = 0.50 -> 0.28  (~1.5s classic snare plate at noon)
        // p1 = 0.75 -> 0.54  (~3.2s spacious hall)
        // p1 = 1.00 -> 0.88  (~12s deep ambient plate, stable without runaway buildup)
        rev_decay = p1 * (0.25f + 0.63f * p1);
        
        // Audio-taper mix response for fine control over subtle reverb levels
        rev_mix   = p2 * (0.35f + 0.65f * p2) * 1.35f;

        // P3: High-frequency absorption & room color (dark warmth to airy shimmer)
        rev_damp  = 0.10f + p3 * 0.65f;
    }

    inline void update_dj_params(float p1, float p2, float p3) {
        // Master DJ Filter
        if (p1 < 0.45f) {
            float val = p1 / 0.45f;
            float cutoff = 100.0f * powf(200.0f, val);
            dj_filter.set(cutoff, 0.707f, AUDIO_FS);
        } else if (p1 > 0.55f) {
            float val = (p1 - 0.55f) / 0.45f;
            float cutoff = 20.0f * powf(450.0f, val);
            dj_filter.set(cutoff, 0.707f, AUDIO_FS);
        } else {
            dj_filter.set(20000.0f, 0.707f, AUDIO_FS);
        }

        // Master Drive & Multi-Stage Wavefold
        if (p2 <= 0.5f) {
            master_drive = p2 * 2.0f; // 0.0 to 1.0 attenuation
            master_fold = 1.0f;
        } else {
            float d = (p2 - 0.5f) * 2.0f;
            master_drive = 1.0f + d * 2.5f;
            master_fold = 1.0f + d * d * 4.5f; // 1.0 to 5.5 wavefold
        }

        // P3: SSL Glue Compressor Threshold (gentle glue -> punchy squash -> heavy crush)
        comp_thresh = 0.12f + (1.0f - p3) * 0.75f;
    }

    inline uint16_t process(float in, float dj_knob, bool is_ext_audio) {
        float dry = in;

        // ── 1. Smooth Sidechain Ducking Recovery ──
        duck_env += (1.0f - duck_env) * 0.00035f; // ~120ms exponential return

        // ── 2. Tape Delay with Analog Pitch Slew ──
        current_delay_samples += (target_delay_samples - current_delay_samples) * 0.0006f;
        float d_read = (float)delay_ptr + (float)DELAY_SIZE - current_delay_samples;
        int d_idx = (int)d_read;
        float d_frac = d_read - d_idx;
        float d_out = delay_buf[d_idx & (DELAY_SIZE - 1)] * (1.0f - d_frac) +
                      delay_buf[(d_idx + 1) & (DELAY_SIZE - 1)] * d_frac;

        // Tape loss filter in feedback loop
        delay_damp += (d_out - delay_damp) * delay_damp_coeff;
        float d_in = dry + asym_sat(delay_damp * delay_fb, 1.2f);
        delay_buf[delay_ptr] = d_in;
        delay_ptr = (delay_ptr + 1) & (DELAY_SIZE - 1);

        float wet_delay = d_out * delay_mix;

        // ── 3. Jon Dattorro Plate Reverb ──
        float wet_reverb = 0.0f;
        if (rev_mix > 0.01f) {
            // Input diffusion through 4 series allpasses
            float diff_in = dry + wet_delay * 0.3f;
            float d1 = diff1.process(diff_in);
            float d2 = diff2.process(d1);
            float d3 = diff3.process(d2);
            float d4 = diff4.process(d3);

            // Left tank cross-coupled with Right tank
            float t1_in = d4 + tank_del2.read() * rev_decay;
            float t1_ap = tank_ap1.process(t1_in);
            // One-pole damping
            tank_lp1 += (t1_ap - tank_lp1) * (1.0f - rev_damp);
            tank_del1.write(tank_lp1);
            float t1_ap2 = tank_ap2.process(tank_del1.read());
            tank_del2.write(t1_ap2);

            // Right tank cross-coupled with Left tank
            float t2_in = d4 + tank_del1.read() * rev_decay;
            float t2_ap = tank_ap3.process(t2_in);
            tank_lp2 += (t2_ap - tank_lp2) * (1.0f - rev_damp);
            tank_del3.write(tank_lp2);
            float t2_ap2 = tank_ap4.process(tank_del3.read());
            tank_del4.write(t2_ap2);

            // Diffused plate output
            wet_reverb = (tank_del1.read() + tank_del2.read() + tank_del3.read() + tank_del4.read()) * 0.18f * rev_mix;
        }

        // Apply kick sidechain ducking to delay and reverb returns
        float wet = (wet_delay + wet_reverb) * duck_env;
        float out = dry + wet;

        // ── 4. SSL-Style Glue Compressor ──
        float rect = fabsf(out);
        if (rect > comp_env) comp_env = comp_attack * (comp_env - rect) + rect;
        else                 comp_env = comp_release * (comp_env - rect) + rect;

        float comp_gain = 1.0f;
        if (comp_env > comp_thresh) {
            comp_gain = comp_thresh + (comp_env - comp_thresh) / comp_ratio;
            comp_gain /= comp_env;
        }
        float makeup = is_ext_audio ? 1.0f : 1.6f;
        out = out * comp_gain * makeup;

        // ── 5. Master DJ Filter ──
        dj_filter.process(out);
        if (dj_knob < 0.45f) {
            out = dj_filter.lp;
        } else if (dj_knob > 0.55f) {
            out = dj_filter.hp;
        }

        // ── 6. Master Drive / Multi-Stage Wavefold ──
        if (master_fold > 1.05f) {
            out = wavefold(out * master_drive, master_fold);
        } else {
            out = soft_clip(out * master_drive);
        }

        // ── 7. DC Blocker & Sigma-Delta Noise Shaper + TPDF Dither ──
        out = dc_blocker.process(out);

        constexpr float PWM_MID = 511.5f;
        float target = PWM_MID + out * PWM_MID * 0.92f;
        float white = rand_bipolar(dither_rng);
        float to_quantize = target + pwm_err + (white * 0.5f);

        int val = (int)to_quantize;
        if (val < 0) val = 0;
        if (val > 1023) val = 1023;

        pwm_err = to_quantize - (float)val;
        return (uint16_t)val;
    }
};
