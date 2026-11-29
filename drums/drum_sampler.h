#pragma once
#include <Arduino.h>
#include <math.h>
#include "dsp_math.h"
#include "drum_samples.h"

#define HAS_USER_KIT (USER_K_LEN > 1)

enum SampleVoiceType {
    VOICE_KICK = 0,
    VOICE_SNARE = 1,
    VOICE_HIHAT = 2
};

struct SampleChannel {
    float pos = -1.0f;
    float inc = 0.5f;
    float vel = 1.0f;
    float env = 0.0f;
    float decay_coeff = 0.999f;
    float choke_env = 1.0f; // Multiplier for smooth anti-click choke
    const int16_t* current_tbl = nullptr;
    int current_len = 0;

    inline void trigger(const int16_t* tbl, int len, float velocity, float pitch_inc, float dec_coeff) {
        current_tbl = tbl;
        current_len = len;
        vel = velocity;
        inc = pitch_inc;
        decay_coeff = dec_coeff;
        env = 1.0f;
        choke_env = 1.0f;
        pos = 0.0f;
    }

    inline void choke() {
        choke_env = 0.0f; // Fast anti-click micro-fade
    }

    inline float process() {
        if (pos < 0.0f || env < 0.0005f || current_tbl == nullptr || current_len <= 1) {
            pos = -1.0f;
            return 0.0f;
        }

        if (pos >= (float)(current_len - 2)) {
            pos = -1.0f;
            return 0.0f;
        }

        int idx = (int)pos;
        float frac = pos - idx;

        // 4-point Hermite boundary clamping
        float y0 = (idx > 0) ? (float)current_tbl[idx - 1] : (float)current_tbl[idx];
        float y1 = (float)current_tbl[idx];
        float y2 = (float)current_tbl[idx + 1];
        float y3 = (idx + 2 < current_len) ? (float)current_tbl[idx + 2] : y2;

        float sample_val = hermite4(y0, y1, y2, y3, frac) * (1.0f / 32768.0f);

        // Advance playback position
        pos += inc;

        // Apply choke ramp or decay
        if (choke_env < 1.0f) {
            env *= 0.982f; // ~2ms clean exponential cut
        } else {
            env *= decay_coeff;
        }

        // Anti-click micro-fadeout in the last 32 samples of the buffer
        float end_fade = 1.0f;
        float remaining = (float)(current_len - 2) - pos;
        if (remaining < 32.0f && remaining > 0.0f) {
            end_fade = remaining * (1.0f / 32.0f);
        }

        return sample_val * vel * env * end_fade;
    }

    inline void reset() {
        pos = -1.0f;
        env = 0.0f;
        choke_env = 1.0f;
        current_tbl = nullptr;
        current_len = 0;
    }
};

struct DrumSampler {
    SampleChannel kick;
    SampleChannel snare;
    SampleChannel hihat;

    const float BASE_RATIO = (float)SAMPLE_RATE / AUDIO_FS; // 22050 / 44100 = 0.50f

    inline void get_sample_info(int kit, SampleVoiceType voice, const int16_t* &tbl, int &len) {
        tbl = nullptr;
        len = 0;
        switch (kit) {
            case 3: // TR-808 (s)
                if (voice == VOICE_KICK)  { tbl = kick_808s; len = KICK_808S_LEN; }
                if (voice == VOICE_SNARE) { tbl = snare_808s; len = SNARE_808S_LEN; }
                if (voice == VOICE_HIHAT) { tbl = hihat_808s; len = HIHAT_808S_LEN; }
                break;
            case 4: // TR-909 (s)
                if (voice == VOICE_KICK)  { tbl = tr909_k; len = TR909_K_LEN; }
                if (voice == VOICE_SNARE) { tbl = tr909_s; len = TR909_S_LEN; }
                if (voice == VOICE_HIHAT) { tbl = tr909_h; len = TR909_H_LEN; }
                break;
            case 5: // TR-606 (s)
                if (voice == VOICE_KICK)  { tbl = tr606_k; len = TR606_K_LEN; }
                if (voice == VOICE_SNARE) { tbl = tr606_s; len = TR606_S_LEN; }
                if (voice == VOICE_HIHAT) { tbl = tr606_h; len = TR606_H_LEN; }
                break;
            case 6: // LinnDrum
                if (voice == VOICE_KICK)  { tbl = linn_k; len = LINN_K_LEN; }
                if (voice == VOICE_SNARE) { tbl = linn_s; len = LINN_S_LEN; }
                if (voice == VOICE_HIHAT) { tbl = linn_h; len = LINN_H_LEN; }
                break;
            case 7: // Simmons SDS-V
                if (voice == VOICE_KICK)  { tbl = simmons_k; len = SIMMONS_K_LEN; }
                if (voice == VOICE_SNARE) { tbl = simmons_s; len = SIMMONS_S_LEN; }
                if (voice == VOICE_HIHAT) { tbl = simmons_h; len = SIMMONS_H_LEN; }
                break;
            case 8: // Rock Drumkit
                if (voice == VOICE_KICK)  { tbl = kick_rock; len = KICK_ROCK_LEN; }
                if (voice == VOICE_SNARE) { tbl = snare_rock; len = SNARE_ROCK_LEN; }
                if (voice == VOICE_HIHAT) { tbl = hihat_rock; len = HIHAT_ROCK_LEN; }
                break;
            case 9: // Grit / Industrial
                if (voice == VOICE_KICK)  { tbl = kick_grit; len = KICK_GRIT_LEN; }
                if (voice == VOICE_SNARE) { tbl = snare_grit; len = SNARE_GRIT_LEN; }
                if (voice == VOICE_HIHAT) {
                    #if HIHAT_GRIT_LEN > 1
                        tbl = hihat_grit; len = HIHAT_GRIT_LEN;
                    #else
                        tbl = tr909_h; len = TR909_H_LEN; // Fallback to 909 hat for Grit kit
                    #endif
                }
                break;
#if HAS_USER_KIT
            case 16: // User Custom Kit
                if (voice == VOICE_KICK)  { tbl = user_k; len = USER_K_LEN; }
                if (voice == VOICE_SNARE) { tbl = user_s; len = USER_S_LEN; }
                if (voice == VOICE_HIHAT) { tbl = user_h; len = USER_H_LEN; }
                break;
#endif
            default:
                if (voice == VOICE_KICK)  { tbl = tr909_k; len = TR909_K_LEN; }
                if (voice == VOICE_SNARE) { tbl = tr909_s; len = TR909_S_LEN; }
                if (voice == VOICE_HIHAT) { tbl = tr909_h; len = TR909_H_LEN; }
                break;
        }
    }

    float kick_drive = 1.0f;
    float snare_drive = 1.0f;
    float hihat_drive = 1.0f;

    inline void trigger_kick(int kit, float vel, float p1, float p2, float p3) {
        const int16_t* tbl; int len;
        get_sample_info(kit, VOICE_KICK, tbl, len);
        float pitch_inc = powf(2.0f, (p1 - 0.5f) * 2.0f) * BASE_RATIO;
        kick_drive = 1.0f + p3 * p3 * 4.5f; // Analog tape drive & saturation

        // Pot 2: Dynamic sample decay/gate
        // p2 >= 0.70: 100% natural, un-gated recorded sample tail!
        // p2 < 0.70: Smooth musical studio gate (20ms micro-click to 700ms body)
        float decay_coeff;
        if (p2 >= 0.70f) {
            decay_coeff = 1.0f; // 100% natural recorded tail, no cut off
        } else {
            float norm = p2 / 0.70f;
            float tau = 0.005f + norm * norm * 0.25f;
            decay_coeff = expf(-1.0f / (tau * AUDIO_FS));
        }
        kick.trigger(tbl, len, vel, pitch_inc, decay_coeff);
    }

    inline void trigger_snare(int kit, float vel, float p1, float p2, float p3) {
        const int16_t* tbl; int len;
        get_sample_info(kit, VOICE_SNARE, tbl, len);
        float pitch_inc = powf(2.0f, (p1 - 0.5f) * 2.0f) * BASE_RATIO;
        snare_drive = 1.0f + p3 * p3 * 2.5f;

        // Pot 2: Dynamic sample decay/gate
        // p2 >= 0.70: 100% natural, un-gated recorded sample tail!
        // p2 < 0.70: Smooth musical studio gate (15ms crack to 550ms full acoustic rattle)
        float decay_coeff;
        if (p2 >= 0.70f) {
            decay_coeff = 1.0f; // 100% natural recorded tail, no cut off
        } else {
            float norm = p2 / 0.70f;
            float tau = 0.004f + norm * norm * 0.20f;
            decay_coeff = expf(-1.0f / (tau * AUDIO_FS));
        }
        snare.trigger(tbl, len, vel, pitch_inc, decay_coeff);
    }

    inline void trigger_hihat(int kit, float vel, float p1, float p2, float p3) {
        const int16_t* tbl; int len;
        get_sample_info(kit, VOICE_HIHAT, tbl, len);
        float pitch_inc = powf(2.0f, (p1 - 0.5f) * 2.0f) * BASE_RATIO;
        hihat_drive = 1.0f + p3 * 2.0f;

        // Pot 2: Closed vs Open Hihat morph
        // p2 < 0.38: Tight, crisp closed hihat (15ms to 75ms)
        // 0.38 <= p2 < 0.70: Half-open sizzling hihat (80ms to 350ms)
        // p2 >= 0.70: Full un-gated open hihat shimmer (100% natural recorded tail)!
        bool is_closed = (p2 < 0.38f);
        float decay_coeff;
        if (p2 >= 0.70f) {
            decay_coeff = 1.0f; // 100% natural recorded tail!
        } else if (is_closed) {
            float norm = p2 / 0.38f;
            float tau = 0.003f + norm * norm * 0.018f;
            decay_coeff = expf(-1.0f / (tau * AUDIO_FS));
        } else {
            float norm = (p2 - 0.38f) / 0.32f;
            float tau = 0.025f + norm * norm * 0.12f;
            decay_coeff = expf(-1.0f / (tau * AUDIO_FS));
        }

        // Closed hihat smoothly chokes any ringing open tail without clicks
        if (is_closed && hihat.env > 0.05f) {
            hihat.choke();
        }
        hihat.trigger(tbl, len, vel, pitch_inc, decay_coeff);
    }

    inline float process() {
        float out = 0.0f;
        float k = kick.process();
        if (kick_drive > 1.05f) k = asym_sat(k, kick_drive);
        out += k * 0.85f;

        float s = snare.process();
        if (snare_drive > 1.05f) s = asym_sat(s, snare_drive);
        out += s * 0.78f;

        float h = hihat.process();
        if (hihat_drive > 1.05f) h = soft_clip(h * hihat_drive);
        out += h * 0.70f;
        return out;
    }

    inline void reset() {
        kick.reset();
        snare.reset();
        hihat.reset();
    }
};
