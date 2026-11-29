#pragma once
#include <Arduino.h>
#include <math.h>
#include "dsp_math.h"

// ═════════════════════════════════════════════════════════════════════════════
//  MASTER FX BUS (Tape Delay, Freeverb, SSL Glue Compressor, DJ Filter, Dither)
// ═════════════════════════════════════════════════════════════════════════════

struct MasterBusFX {
    // ── Tape Delay ──
    static constexpr int DELAY_SIZE = 32768; // ~0.74s at 44.1kHz
    float delay_buf[DELAY_SIZE] = {0};
    int delay_ptr = 0;
    float target_delay_samples = 12000.0f;
    float current_delay_samples = 12000.0f;
    float delay_fb = 0.0f;
    float delay_mix = 0.0f;
    float delay_damp = 0.0f;

    // ── Schroeder-Moorer Freeverb (Tuned for 44.1kHz) ──
    static constexpr int COMB_COUNT = 8;
    static constexpr int ALLPASS_COUNT = 4;
    const int comb_lengths[COMB_COUNT] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
    const int allpass_lengths[ALLPASS_COUNT] = { 225, 154, 116, 83 };

    float comb_buf[COMB_COUNT][1700] = {{0}};
    int comb_ptr[COMB_COUNT] = {0};
    float comb_damp[COMB_COUNT] = {0};

    float allpass_buf[ALLPASS_COUNT][256] = {{0}};
    int allpass_ptr[ALLPASS_COUNT] = {0};

    float rev_room_size = 0.82f;
    float rev_damp = 0.35f;
    float rev_mix = 0.0f;

    // ── SSL-Style Master Bus Glue Compressor ──
    float comp_env = 0.0f;
    float comp_thresh = 0.35f;
    float comp_ratio = 4.0f;
    float comp_attack = 0.0f;
    float comp_release = 0.0f;

    // ── Master DJ Resonant Filter ──
    Resonator dj_filter;
    float master_drive = 1.0f;

    // ── DC Blocker & Noise Shaper ──
    DCBlocker dc_blocker;
    float pwm_err = 0.0f;
    uint32_t dither_rng = 54321;

    inline void init() {
        // Fast 5ms attack, 100ms release for punchy glue
        comp_attack  = expf(-1.0f / (0.005f * AUDIO_FS));
        comp_release = expf(-1.0f / (0.100f * AUDIO_FS));
        reset();
    }

    inline void reset() {
        for (int i = 0; i < DELAY_SIZE; i++) delay_buf[i] = 0.0f;
        delay_ptr = 0;
        current_delay_samples = target_delay_samples;
        delay_damp = 0.0f;

        for (int i = 0; i < COMB_COUNT; i++) {
            for (int j = 0; j < 1700; j++) comb_buf[i][j] = 0.0f;
            comb_ptr[i] = 0;
            comb_damp[i] = 0.0f;
        }
        for (int i = 0; i < ALLPASS_COUNT; i++) {
            for (int j = 0; j < 256; j++) allpass_buf[i][j] = 0.0f;
            allpass_ptr[i] = 0;
        }

        comp_env = 0.0f;
        dj_filter.reset();
        dc_blocker.reset();
        pwm_err = 0.0f;
    }

    inline void update_delay_params(float p1, float p2, uint32_t clock_period_ms, bool clock_active) {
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
    }

    inline void update_reverb_params(float p1, float p2) {
        rev_room_size = 0.65f + p1 * 0.32f; // 0.65 to 0.97
        rev_mix       = p2 * 1.35f;
        rev_damp      = 0.35f;
    }

    inline void update_dj_params(float p1, float p2) {
        // Master DJ Filter
        if (p1 < 0.45f) {
            // Lowpass: 100Hz up to 20kHz
            float val = p1 / 0.45f;
            float cutoff = 100.0f * powf(200.0f, val);
            dj_filter.set(cutoff, 0.707f, AUDIO_FS);
        } else if (p1 > 0.55f) {
            // Highpass: 20Hz up to 9kHz
            float val = (p1 - 0.55f) / 0.45f;
            float cutoff = 20.0f * powf(450.0f, val);
            dj_filter.set(cutoff, 0.707f, AUDIO_FS);
        } else {
            // 0.45 - 0.55: Clean bypass
            dj_filter.set(20000.0f, 0.707f, AUDIO_FS);
        }

        // Master Drive / Saturation
        if (p2 <= 0.5f) {
            master_drive = p2 * 2.0f; // 0.0 to 1.0 attenuation
        } else {
            float d = (p2 - 0.5f) * 2.0f;
            master_drive = 1.0f + d * d * 8.0f; // 1.0 to 9.0 warm saturation
        }
    }

    // Process the full master bus chain on a sample
    inline uint16_t process(float in, float dj_knob, bool is_ext_audio) {
        float dry = in;

        // ── 1. Tape Delay with Analog Pitch Slew ──
        current_delay_samples += (target_delay_samples - current_delay_samples) * 0.0006f;
        float d_read = (float)delay_ptr + (float)DELAY_SIZE - current_delay_samples;
        int d_idx = (int)d_read;
        float d_frac = d_read - d_idx;
        float d_out = delay_buf[d_idx & (DELAY_SIZE - 1)] * (1.0f - d_frac) +
                      delay_buf[(d_idx + 1) & (DELAY_SIZE - 1)] * d_frac;

        // Tape loss lowpass filter in feedback loop
        delay_damp += (d_out - delay_damp) * 0.45f;
        float d_in = dry + asym_sat(delay_damp * delay_fb, 1.2f);
        delay_buf[delay_ptr] = d_in;
        delay_ptr = (delay_ptr + 1) & (DELAY_SIZE - 1);

        float delay_mixed = dry + d_out * delay_mix;

        // ── 2. Schroeder-Moorer Room Reverb ──
        float rv_out = 0.0f;
        if (rev_mix > 0.01f) {
            for (int i = 0; i < COMB_COUNT; i++) {
                float delayed = comb_buf[i][comb_ptr[i]];
                comb_damp[i] = delayed * (1.0f - rev_damp) + comb_damp[i] * rev_damp;
                comb_buf[i][comb_ptr[i]] = delay_mixed + comb_damp[i] * rev_room_size;
                comb_ptr[i] = (comb_ptr[i] + 1) % comb_lengths[i];
                rv_out += delayed;
            }
            for (int i = 0; i < ALLPASS_COUNT; i++) {
                float delayed = allpass_buf[i][allpass_ptr[i]];
                float ap_out = -rv_out * 0.5f + delayed;
                allpass_buf[i][allpass_ptr[i]] = rv_out + delayed * 0.5f;
                allpass_ptr[i] = (allpass_ptr[i] + 1) % allpass_lengths[i];
                rv_out = ap_out;
            }
        }
        float out = delay_mixed + rv_out * 0.14f * rev_mix;

        // ── 3. SSL-Style Glue Compressor ──
        float rect = fabsf(out);
        if (rect > comp_env) comp_env = comp_attack * (comp_env - rect) + rect;
        else                 comp_env = comp_release * (comp_env - rect) + rect;

        float comp_gain = 1.0f;
        if (comp_env > comp_thresh) {
            comp_gain = comp_thresh + (comp_env - comp_thresh) / comp_ratio;
            comp_gain /= comp_env;
        }
        float makeup = is_ext_audio ? 1.0f : 1.7f;
        out = out * comp_gain * makeup;

        // ── 4. Master DJ Filter ──
        dj_filter.process(out);
        if (dj_knob < 0.45f) {
            out = dj_filter.lp;
        } else if (dj_knob > 0.55f) {
            out = dj_filter.hp;
        }

        // ── 5. Master Saturation & DC Block ──
        out = soft_clip(out * master_drive);
        out = dc_blocker.process(out);

        // ── 6. 1st-Order Sigma-Delta Noise Shaper + TPDF Dither ──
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
