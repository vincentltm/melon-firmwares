#pragma once
#include <Arduino.h>
#include <math.h>
#include "dsp_math.h"

// ═════════════════════════════════════════════════════════════════════════════
//  1. KICK SYNTHESIS ENGINE (808, 909, Realistic)
// ═════════════════════════════════════════════════════════════════════════════
struct KickVoice {
    float env = 0.0f;
    float pitch_env1 = 0.0f; // Fast transient pitch drop (knock/click)
    float pitch_env2 = 0.0f; // Body pitch decay (musical fundamental)
    float phase = 0.0f;
    float click_phase = 0.0f;
    float base_inc = 0.001f;
    float decay_coeff = 0.999f;
    float vel = 1.0f;
    float pitch_sweep_depth = 140.0f; // Macro morph from p1 (gentle drop -> punchy sweep -> laser plunge)
    float click_level = 0.3f;         // Macro morph from p1 (soft beater -> hard crack)
    float drive_level = 1.2f;         // Macro morph from p2 (clean -> warm tape -> roaring saturation)
    uint32_t rng = 12345;

    inline void trigger(float velocity, int kit) {
        vel = velocity;
        env = vel;
        pitch_env1 = vel;
        pitch_env2 = vel;
        phase = 0.0f;
        click_phase = 0.0f;
    }

    inline void update_params(float p1, float p2, float p3, int kit) {
        // ── Pot 1: Base Pitch & Punch Morph ──
        float base_hz = 36.0f + p1 * 58.0f; // 36Hz (sub) to 94Hz (punch)
        base_inc = base_hz * INV_FS;
        // Non-linear pitch sweep: low p1 = 80Hz soft drop; high p1 = 650Hz explosive snap
        pitch_sweep_depth = 75.0f + p1 * p1 * 580.0f;
        click_level = 0.05f + p1 * p1 * 1.3f;

        // ── Pot 2: Decay (T60: 55ms tight pocket thud to 2.0s sub boom) ──
        float tau = 0.008f + p2 * p2 * 0.28f;
        decay_coeff = expf(-1.0f / (tau * AUDIO_FS));

        // ── Pot 3: Analog Drive / Saturation / Wavefold Grit ──
        drive_level = 1.0f + p3 * p3 * 5.0f; // 1.0x (clean) to 6.0x (heavy saturation)
    }

    inline float process(int kit) {
        if (env < 0.0005f) return 0.0f;

        float k_out = 0.0f;

        if (kit == 0) {
            // ── 808 Analog Kick ──
            float pitch_mod = (pitch_env1 * pitch_sweep_depth + pitch_env2 * 35.0f) * INV_FS;
            phase += base_inc + pitch_mod;
            if (phase >= 1.0f) phase -= 1.0f;

            float body = sinf(phase * TWO_PI) * env;
            // Warm asymmetrical diode/tube saturation with dynamic drive
            k_out = asym_sat(body, (drive_level + vel * 0.4f));

            pitch_env1 *= 0.975f;
            pitch_env2 *= 0.996f;
        }
        else if (kit == 1) {
            // ── 909 Punchy Kick ──
            float pitch_mod = (pitch_env1 * pitch_env1 * pitch_sweep_depth * 1.2f + pitch_env2 * 50.0f) * INV_FS;
            phase += base_inc + pitch_mod;
            if (phase >= 1.0f) phase -= 1.0f;

            float body = sinf(phase * TWO_PI);

            // Beater click: fast impulse at 4.5kHz scaled by click_level
            click_phase += 4500.0f * INV_FS;
            if (click_phase >= 1.0f) click_phase -= 1.0f;
            float click = (click_phase > 0.5f ? 1.0f : -1.0f) * pitch_env1 * click_level;

            k_out = soft_clip((body + click) * env * (drive_level + vel * 0.6f));

            pitch_env1 *= 0.970f;
            pitch_env2 *= 0.994f;
        }
        else {
            // ── Realistic / Modern Acoustic Kick ──
            float pitch_mod = (pitch_env1 * pitch_env1 * pitch_sweep_depth * 0.85f) * INV_FS;
            phase += base_inc + pitch_mod;
            if (phase >= 1.0f) phase -= 1.0f;

            float body = sinf(phase * TWO_PI);

            click_phase += 3600.0f * INV_FS;
            if (click_phase >= 1.0f) click_phase -= 1.0f;
            float click = sinf(click_phase * TWO_PI) * pitch_env1 * click_level;

            k_out = tanhf((body + click) * env * drive_level);

            pitch_env1 *= 0.965f;
            pitch_env2 *= 0.990f;
        }

        env *= decay_coeff;
        return k_out * 0.85f;
    }

    inline void reset() {
        env = 0.0f;
        pitch_env1 = 0.0f;
        pitch_env2 = 0.0f;
        phase = 0.0f;
    }
};

// ═════════════════════════════════════════════════════════════════════════════
//  2. SNARE SYNTHESIS ENGINE (808, 909, Realistic)
// ═════════════════════════════════════════════════════════════════════════════
struct SnareVoice {
    float exciter_env = 0.0f;
    float noise_env = 0.0f;
    float phase1 = 0.0f;
    float phase2 = 0.0f;
    float inc1 = 0.003f;
    float inc2 = 0.005f;
    float noise_coeff = 0.998f;
    float vel = 1.0f;
    float tone_weight = 1.0f;      // Macro morph from p2 (woody rim -> balanced -> noise wash)
    float noise_weight = 1.2f;     // Macro morph from p2
    float wire_sat = 1.2f;         // Macro morph from p2
    float membrane_ratio = 1.59f;  // Macro morph from p1 (loose resonant -> tight piccolo)
    Resonator wire_filter;
    uint32_t rng = 67890;
    float pink_b0 = 0.0f, pink_b1 = 0.0f, pink_b2 = 0.0f;

    inline void trigger(float velocity, int kit) {
        vel = velocity;
        exciter_env = vel;
        noise_env = vel;
        phase1 = 0.0f;
        phase2 = 0.0f;
    }

    inline void update_params(float p1, float p2, float p3, int kit) {
        // ── Pot 1: Tune, Shell Tension, and Wire Brightness Morph ──
        float f0 = 135.0f + p1 * 210.0f; // 135Hz (deep loose snare) to 345Hz (piccolo crack)
        inc1 = f0 * INV_FS;
        membrane_ratio = 1.45f + p1 * 0.42f; // Loose coupling (1.45x) to tight ring (1.87x)
        inc2 = f0 * membrane_ratio * INV_FS;

        float wire_cutoff = 1200.0f + p1 * p1 * 5300.0f; // Dark wires (1.2kHz) to bright sizzle (6.5kHz)
        wire_filter.set(wire_cutoff, 2.0f + p1 * 0.6f, AUDIO_FS);

        // ── Pot 2: Snappy Decay (T60: 30ms dry piccolo snap to 1.0s explosive splash) ──
        float tau = 0.0045f + p2 * p2 * 0.14f;
        noise_coeff = expf(-1.0f / (tau * AUDIO_FS));

        // ── Pot 3: Tone-to-Noise Character & Sizzle Wash ──
        // p3 = 0.0: Woody acoustic rim / shell tone dominates
        // p3 = 0.5: Balanced studio snare
        // p3 = 1.0: Sizzling trashy noise wash & heavy saturation
        tone_weight = 1.8f - p3 * 1.4f;
        noise_weight = 0.25f + p3 * p3 * 2.45f;
        wire_sat = 1.0f + p3 * 1.6f;
    }

    inline float process(int kit) {
        if (noise_env < 0.0005f && exciter_env < 0.0005f) return 0.0f;

        // Generate Paul Kellet pink noise for authentic wire sizzle
        float white = rand_bipolar(rng);
        pink_b0 = 0.99765f * pink_b0 + white * 0.0990460f;
        pink_b1 = 0.96300f * pink_b1 + white * 0.2965164f;
        pink_b2 = 0.57000f * pink_b2 + white * 1.0526913f;
        float pink = (pink_b0 + pink_b1 + pink_b2 + white * 0.1848f) * 0.16f;

        wire_filter.process(pink);

        float s_out = 0.0f;

        if (kit == 0) {
            // ── 808 Snare ──
            phase1 += inc1; if (phase1 >= 1.0f) phase1 -= 1.0f;
            phase2 += inc1 * membrane_ratio; if (phase2 >= 1.0f) phase2 -= 1.0f;

            float tones = (sinf(phase1 * TWO_PI) + sinf(phase2 * TWO_PI) * 0.5f) * exciter_env;
            float noise = wire_filter.hp * noise_env;
            s_out = (tones * tone_weight + noise * noise_weight) * 0.8f;
        }
        else if (kit == 1) {
            // ── 909 Snare ──
            float pitch_mod = exciter_env * 220.0f * INV_FS;
            phase1 += inc1 + pitch_mod; if (phase1 >= 1.0f) phase1 -= 1.0f;

            float tone = sinf(phase1 * TWO_PI) * exciter_env;
            float noise = wire_filter.bp * noise_env;
            s_out = (tone * tone_weight * 1.2f + noise * noise_weight * 1.1f) * 0.82f;
        }
        else {
            // ── Realistic Membrane + Snappy Wires ──
            float pitch_mod = exciter_env * 160.0f * INV_FS;
            phase1 += inc1 + pitch_mod; if (phase1 >= 1.0f) phase1 -= 1.0f;
            phase2 += inc2 + pitch_mod; if (phase2 >= 1.0f) phase2 -= 1.0f;

            float membrane = (sinf(phase1 * TWO_PI) + sinf(phase2 * TWO_PI) * 0.7f) * 0.5f * exciter_env;
            float noise = (wire_filter.hp * 0.7f + wire_filter.bp * 0.5f) * noise_env;
            s_out = (membrane * tone_weight * 1.3f + noise * noise_weight * 1.3f) * 0.75f;
        }

        exciter_env *= 0.9968f;
        noise_env *= noise_coeff;
        return asym_sat(s_out, wire_sat);
    }

    inline void reset() {
        exciter_env = 0.0f;
        noise_env = 0.0f;
        phase1 = phase2 = 0.0f;
        pink_b0 = pink_b1 = pink_b2 = 0.0f;
        wire_filter.reset();
    }
};

// ═════════════════════════════════════════════════════════════════════════════
//  3. HIHAT SYNTHESIS ENGINE (808 Magic Cluster & Waveguide Cymbal)
// ═════════════════════════════════════════════════════════════════════════════
struct HihatVoice {
    float exciter_env = 0.0f;
    float gate_env = 0.0f;
    float choke_env = 1.0f;   // Smooth anti-click choke multiplier
    float decay_coeff = 0.998f;
    float gate_coeff = 0.999f;
    float vel = 1.0f;

    // 808 Schmitt-trigger magic cluster phases & increments
    float sq_phase[6] = {0};
    float sq_inc[6] = {0};
    const float cluster_hz[6] = { 205.3f, 304.4f, 369.6f, 522.7f, 540.0f, 800.0f };
    float sizzle_noise_mix = 0.0f; // Macro morph from p1 (vintage metal -> modern sizzle)
    Resonator color_filter;
    Resonator bandpass_filter;

    // Waveguide comb delay lines
    static constexpr int COMB_MAX = 64;
    float hc[6][COMB_MAX] = {{0}};
    int hc_ptr = 0;
    const int hl[6] = {11, 17, 23, 31, 41, 47};

    uint32_t rng = 13579;

    inline void init() {
        for (int i = 0; i < 6; i++) {
            sq_inc[i] = cluster_hz[i] * INV_FS;
            sq_phase[i] = 0.0f;
        }
    }

    inline void trigger(float velocity, int kit) {
        vel = velocity;
        exciter_env = vel;
        gate_env = vel;
        choke_env = 1.0f;
    }

    // Choke action (closed hihat cut off)
    inline void choke() {
        choke_env = 0.0f; // Rapidly ramped in audio loop to prevent pops
    }

    inline void update_params(float p1, float p2, float p3, int kit) {
        // ── Pot 1: Cluster Tuning ──
        float cluster_mult = 0.65f + p1 * 0.95f; // 0.65x (deep dark clang) to 1.60x (tight high sizzle)
        for (int i = 0; i < 6; i++) {
            sq_inc[i] = cluster_hz[i] * cluster_mult * INV_FS;
        }

        // ── Pot 2: Decay & Resonant Bloom (T60: 17ms laser-tight tick to 1.1s open shimmer) ──
        float tau = 0.0025f + p2 * p2 * 0.16f;
        decay_coeff = expf(-1.0f / (tau * AUDIO_FS));
        gate_coeff = expf(-1.0f / (tau * 1.5f * AUDIO_FS));

        // ── Pot 3: Noise Sizzle Mix & Resonance ──
        sizzle_noise_mix = p3 * 0.85f; // 0.0 (pure vintage cluster) to 0.85 (modern noise sizzle)
        float res_q = 0.707f + p3 * 1.2f;

        if (kit == 0) {
            // 808: Highpass from 3.5kHz to 10kHz
            float hp_freq = 3500.0f + p1 * p1 * 6500.0f;
            color_filter.set(hp_freq, res_q, AUDIO_FS);
        } else if (kit == 1) {
            // 909: Dual Bandpass + Highpass
            float bp_freq = 2400.0f + p1 * 4000.0f;
            bandpass_filter.set(bp_freq, 1.6f + p3 * 0.8f, AUDIO_FS);
            color_filter.set(bp_freq * 1.45f, res_q, AUDIO_FS);
        } else {
            // Realistic Cymbal: Color controls highpass brightness & waveguide shimmer
            float hp_freq = 2800.0f + p1 * p1 * 7500.0f;
            color_filter.set(hp_freq, res_q, AUDIO_FS);
        }
    }

    inline float process(int kit) {
        if (gate_env < 0.0005f) return 0.0f;

        float h_out = 0.0f;

        if (kit == 0 || kit == 1) {
            // ── 808/909 Inharmonic Metal Cluster ──
            float metal = 0.0f;
            for (int i = 0; i < 6; i++) {
                sq_phase[i] += sq_inc[i];
                if (sq_phase[i] >= 1.0f) sq_phase[i] -= 1.0f;
                metal += (sq_phase[i] > 0.5f) ? 1.0f : -1.0f;
            }
            metal *= 0.1666f; // Sum normalization

            // Sizzle blend: add high-frequency noise for modern hat shimmer
            if (sizzle_noise_mix > 0.01f) {
                float white = rand_bipolar(rng);
                metal = metal * (1.0f - sizzle_noise_mix * 0.35f) + white * sizzle_noise_mix * 0.45f;
            }

            if (kit == 0) {
                // 808: Diode clipping + Highpass
                color_filter.process(metal);
                h_out = color_filter.hp * exciter_env * 1.6f;
            } else {
                // 909: Bandpass + Highpass
                bandpass_filter.process(metal);
                color_filter.process(bandpass_filter.bp);
                h_out = color_filter.hp * exciter_env * 1.6f;
            }
        }
        else {
            // ── Realistic Physical Waveguide Cymbal ──
            float white = rand_bipolar(rng);
            float exciter = white * exciter_env * vel;
            if (exciter_env > 0.95f) exciter += 4.0f * vel; // Initial strike spike

            float sum_comb = 0.0f;
            const float fb = 0.86f;
            for (int i = 0; i < 6; i++) {
                float delayed = hc[i][(hc_ptr + COMB_MAX - hl[i]) & (COMB_MAX - 1)];
                hc[i][hc_ptr] = exciter + delayed * fb;
                sum_comb += delayed;
            }
            hc_ptr = (hc_ptr + 1) & (COMB_MAX - 1);

            color_filter.process(sum_comb * 0.1666f);
            h_out = color_filter.hp * 1.1f;
        }

        // Apply choke anti-click ramp
        if (choke_env < 1.0f) {
            exciter_env *= 0.985f; // Fast 2ms choke ramp
            gate_env *= 0.985f;
        } else {
            exciter_env *= decay_coeff;
            gate_env *= gate_coeff;
        }

        return h_out * 0.8f;
    }

    inline void reset() {
        exciter_env = 0.0f;
        gate_env = 0.0f;
        choke_env = 1.0f;
        for (int i = 0; i < 6; i++) {
            for (int j = 0; j < COMB_MAX; j++) hc[i][j] = 0.0f;
        }
        color_filter.reset();
        bandpass_filter.reset();
    }
};

// ═════════════════════════════════════════════════════════════════════════════
//  4. MODAL BELLS SYNTHESIS ENGINE (Kit 10)
// ═════════════════════════════════════════════════════════════════════════════
struct BellVoice {
    Resonator bell1, bell2, bell3;
    float env1 = 0.0f, env2 = 0.0f, env3 = 0.0f;
    float decay1 = 0.999f, decay2 = 0.998f, decay3 = 0.997f;
    uint32_t rng = 24680;

    inline void trigger(int voice_idx, float vel) {
        if (voice_idx == 0) env1 = vel;
        else if (voice_idx == 1) env2 = vel;
        else env3 = vel;
    }

    inline void update_params(float p1_k, float p2_k, float p3_k, float p1_s, float p2_s, float p3_s, float p1_h, float p2_h, float p3_h) {
        float f1 = 60.0f + p1_k * 400.0f;
        float f2 = 400.0f + p1_s * 2000.0f;
        float f3 = 1000.0f + p1_h * 6000.0f;

        bell1.set(f1, 40.0f + p3_k * 250.0f, AUDIO_FS);
        bell2.set(f2, 35.0f + p3_s * 220.0f, AUDIO_FS);
        bell3.set(f3, 30.0f + p3_h * 200.0f, AUDIO_FS);

        // Perceptual decay: 80ms short chime to 2.5s singing bowl
        float t1 = 0.012f + p2_k * p2_k * 0.35f;
        float t2 = 0.010f + p2_s * p2_s * 0.30f;
        float t3 = 0.008f + p2_h * p2_h * 0.25f;
        decay1 = expf(-1.0f / (t1 * AUDIO_FS));
        decay2 = expf(-1.0f / (t2 * AUDIO_FS));
        decay3 = expf(-1.0f / (t3 * AUDIO_FS));
    }

    inline float process() {
        float white = rand_bipolar(rng);
        float s1 = (env1 > 0.005f) ? (white * env1 * 0.25f) : 0.0f;
        float s2 = (env2 > 0.005f) ? (white * env2 * 0.25f) : 0.0f;
        float s3 = (env3 > 0.005f) ? (white * env3 * 0.25f) : 0.0f;

        bell1.process(s1);
        bell2.process(s2);
        bell3.process(s3);

        env1 *= 0.985f;
        env2 *= 0.985f;
        env3 *= 0.985f;

        return (bell1.bp * 2.5f + bell2.bp * 2.0f + bell3.bp * 1.5f);
    }

    inline void reset() {
        env1 = env2 = env3 = 0.0f;
        bell1.reset(); bell2.reset(); bell3.reset();
    }
};

// ═════════════════════════════════════════════════════════════════════════════
//  5. FM PERCUSSION ENGINE (Kit 11) - True Phase Modulation + Feedback
// ═════════════════════════════════════════════════════════════════════════════
struct FMVoice {
    float p1 = 0, m1 = 0, p2 = 0, m2 = 0, p3 = 0, m3 = 0;
    float inc1 = 0, inc2 = 0, inc3 = 0;
    float ratio1 = 2.0f, ratio2 = 2.4f, ratio3 = 3.7f;
    float amt1 = 0, amt2 = 0, amt3 = 0;
    float env1 = 0, env2 = 0, env3 = 0;
    float fb1 = 0, fb2 = 0, fb3 = 0;
    float dec1 = 0.999f, dec2 = 0.996f, dec3 = 0.991f;

    inline void trigger(int voice_idx, float vel) {
        if (voice_idx == 0) { env1 = vel; p1 = 0; m1 = 0; fb1 = 0; }
        else if (voice_idx == 1) { env2 = vel; p2 = 0; m2 = 0; fb2 = 0; }
        else { env3 = vel; p3 = 0; m3 = 0; fb3 = 0; }
    }

    inline void update_params(float p1_k, float p2_k, float p3_k, float p1_s, float p2_s, float p3_s, float p1_h, float p2_h, float p3_h) {
        inc1 = (40.0f + p1_k * 220.0f) * INV_FS;
        inc2 = (200.0f + p1_s * 1000.0f) * INV_FS;
        inc3 = (1000.0f + p1_h * 8000.0f) * INV_FS;

        // Pot 2: Decay (tau from 12ms punch to 1.5s ringing chime)
        float t1 = 0.012f + p2_k * p2_k * 0.24f;
        float t2 = 0.008f + p2_s * p2_s * 0.16f;
        float t3 = 0.004f + p2_h * p2_h * 0.18f;
        dec1 = expf(-1.0f / (t1 * AUDIO_FS));
        dec2 = expf(-1.0f / (t2 * AUDIO_FS));
        dec3 = expf(-1.0f / (t3 * AUDIO_FS));

        amt1 = 0.3f + p3_k * 4.5f;
        amt2 = 0.4f + p3_s * 6.0f;
        amt3 = 0.5f + p3_h * 8.5f;

        ratio1 = 1.0f + (int)(p3_k * 4.0f);
        ratio2 = 1.5f + p3_s * 4.0f;
        ratio3 = 2.0f + p3_h * 5.5f;
    }

    inline float process() {
        float out = 0.0f;

        // Operator 1: Sub FM Kick (Self-modulating feedback operator)
        if (env1 > 0.001f) {
            m1 += inc1 * ratio1; if (m1 > 1.0f) m1 -= 1.0f;
            float mod = sinf(m1 * TWO_PI + fb1 * 0.4f) * amt1 * env1;
            fb1 = mod;
            p1 += inc1; if (p1 > 1.0f) p1 -= 1.0f;
            out += sinf((p1 + mod) * TWO_PI) * env1 * 1.1f;
            env1 *= dec1;
        }

        // Operator 2: Resonant Wood/Snare FM
        if (env2 > 0.001f) {
            m2 += inc2 * ratio2; if (m2 > 1.0f) m2 -= 1.0f;
            float mod = sinf(m2 * TWO_PI) * amt2 * env2;
            p2 += inc2; if (p2 > 1.0f) p2 -= 1.0f;
            out += sinf((p2 + mod) * TWO_PI) * env2 * 1.0f;
            env2 *= dec2;
        }

        // Operator 3: Metallic Inharmonic Clang
        if (env3 > 0.001f) {
            m3 += inc3 * ratio3; if (m3 > 1.0f) m3 -= 1.0f;
            float mod = sinf(m3 * TWO_PI + fb3 * 0.8f) * amt3 * env3;
            fb3 = mod;
            p3 += inc3; if (p3 > 1.0f) p3 -= 1.0f;
            out += sinf((p3 + mod) * TWO_PI) * env3 * 0.9f;
            env3 *= dec3;
        }

        return out;
    }

    inline void reset() {
        env1 = env2 = env3 = 0.0f;
        p1 = p2 = p3 = 0.0f;
        m1 = m2 = m3 = 0.0f;
        fb1 = fb2 = fb3 = 0.0f;
    }
};

// ═════════════════════════════════════════════════════════════════════════════
//  6. ANALOG TOMS ENGINE (Kit 12) - Bridged-T with Downward Pitch Sweep
// ═════════════════════════════════════════════════════════════════════════════
struct TomVoice {
    Resonator tom_f1, tom_f2, tom_f3;
    float env1 = 0, env2 = 0, env3 = 0;
    float base_f1 = 60.0f, base_f2 = 100.0f, base_f3 = 150.0f;
    float q1 = 15.0f, q2 = 15.0f, q3 = 15.0f;
    float glide1 = 0.8f, glide2 = 0.8f, glide3 = 0.8f;
    float tom_dec1 = 0.94f, tom_dec2 = 0.94f, tom_dec3 = 0.94f;

    inline void trigger(int voice_idx, float vel) {
        if (voice_idx == 0) env1 = vel;
        else if (voice_idx == 1) env2 = vel;
        else env3 = vel;
    }

    inline void update_params(float p1_k, float p2_k, float p3_k, float p1_s, float p2_s, float p3_s, float p1_h, float p2_h, float p3_h) {
        base_f1 = 55.0f + p1_k * 140.0f;
        base_f2 = 90.0f + p1_s * 220.0f;
        base_f3 = 140.0f + p1_h * 320.0f;

        // Pot 2: Decay & Resonator Ring (tight dry thump to singing 808 tom)
        q1 = 6.0f + p2_k * p2_k * 75.0f;
        q2 = 6.0f + p2_s * p2_s * 75.0f;
        q3 = 6.0f + p2_h * p2_h * 75.0f;

        tom_dec1 = 0.88f + p2_k * 0.115f;
        tom_dec2 = 0.88f + p2_s * 0.115f;
        tom_dec3 = 0.88f + p2_h * 0.115f;

        glide1 = 0.2f + p3_k * 1.8f;
        glide2 = 0.2f + p3_s * 1.8f;
        glide3 = 0.2f + p3_h * 1.8f;
    }

    inline float process() {
        // Dynamic pitch-bend on impact (808 tom pitch glide)
        float cur_f1 = base_f1 * (1.0f + env1 * glide1);
        float cur_f2 = base_f2 * (1.0f + env2 * glide2);
        float cur_f3 = base_f3 * (1.0f + env3 * glide3);

        tom_f1.set(cur_f1, q1, AUDIO_FS);
        tom_f2.set(cur_f2, q2, AUDIO_FS);
        tom_f3.set(cur_f3, q3, AUDIO_FS);

        float s1 = (env1 > 0.01f) ? env1 : 0.0f;
        float s2 = (env2 > 0.01f) ? env2 : 0.0f;
        float s3 = (env3 > 0.01f) ? env3 : 0.0f;

        tom_f1.process(s1);
        tom_f2.process(s2);
        tom_f3.process(s3);

        env1 *= tom_dec1;
        env2 *= tom_dec2;
        env3 *= tom_dec3;

        return (tom_f1.bp * 3.8f + tom_f2.bp * 3.2f + tom_f3.bp * 2.8f);
    }


    inline void reset() {
        env1 = env2 = env3 = 0.0f;
        tom_f1.reset(); tom_f2.reset(); tom_f3.reset();
    }
};

// ═════════════════════════════════════════════════════════════════════════════
//  7. VIRTUAL ANALOG 303 BASSLINE ENGINE (Kit 13)
// ═════════════════════════════════════════════════════════════════════════════
struct BassVoice {
    float phase = 0.0f;
    float sub_phase = 0.0f;
    float inc = 0.0f;
    float target_inc = 0.0f;
    bool  slide = false;
    float env = 0.0f;
    float filter_env = 0.0f;
    float vel = 1.0f;
    bool  accent = false;
    Resonator filter;

    inline void trigger(float pitch_hz, bool is_accent, bool is_slide, bool is_tie) {
        target_inc = pitch_hz * INV_FS;
        slide = is_slide;
        accent = is_accent;
        vel = is_accent ? 1.35f : 1.0f;

        if (!is_tie) {
            env = 1.0f;
            filter_env = 1.0f;
        }
        if (!slide && !is_tie) {
            inc = target_inc;
        }
    }

    inline float process(float shape, float cutoff_norm, float env_amt, float res_norm, float decay_norm) {
        // 60ms authentic portamento slide slew
        if (slide) {
            inc += (target_inc - inc) * 0.0012f;
        } else {
            inc = target_inc;
        }

        phase += inc;
        if (phase > 1.0f) phase -= 1.0f;

        // Anti-aliased PolyBLEP Saw & Square
        float osc_saw = (phase * 2.0f - 1.0f) - poly_blep(phase, inc);
        float osc_sq  = (phase < 0.5f ? 1.0f : -1.0f) + poly_blep(phase, inc) - poly_blep(fmodf(phase + 0.5f, 1.0f), inc);
        float osc = osc_saw * (1.0f - shape) + osc_sq * shape;

        // Sub-oscillator for low-end body
        sub_phase += inc * 0.5f; if (sub_phase > 1.0f) sub_phase -= 1.0f;
        osc += (sub_phase < 0.5f ? 0.25f : -0.25f) * (1.0f - shape * 0.5f);

        float amp_env = env * (accent ? 1.4f : 1.0f);
        float raw_audio = osc * amp_env * 0.75f;

        // Diode-ladder emulation: Cutoff with envelope bite + resonance boost on accent
        float cutoff = 35.0f + cutoff_norm * 5500.0f + (filter_env * env_amt * 8500.0f) * (accent ? 1.45f : 1.0f);
        float res = 0.8f + res_norm * 28.0f;

        filter.set(cutoff, res, AUDIO_FS);
        // Non-linear saturation inside the filter loop
        filter.process(asym_sat(raw_audio, 1.2f));

        float out = filter.lp * 2.2f;

        float decay_coeff = 0.995f + decay_norm * 0.0048f;
        env *= decay_coeff;
        filter_env *= decay_coeff;
        if (accent && env < 0.01f) accent = false;

        return out;
    }

    inline void reset() {
        env = 0.0f;
        filter_env = 0.0f;
        phase = sub_phase = 0.0f;
        filter.reset();
    }
};

// ═════════════════════════════════════════════════════════════════════════════
//  8. INDUSTRIAL BIA PERCUSSION ENGINE (Noise Engineering Style)
// ═════════════════════════════════════════════════════════════════════════════
struct IndustrialVoice {
    // Voice 0: Industrial Wavefolded Kick
    float k_phase = 0.0f;
    float k_env = 0.0f;
    float k_pitch_env = 0.0f;
    float k_base_inc = 0.001f;
    float k_decay = 0.999f;
    float k_fold = 2.0f;
    float k_vel = 1.0f;

    // Voice 1: Inharmonic Folded Snare / Metal Perc
    float s_phase1 = 0.0f, s_phase2 = 0.0f;
    float s_env = 0.0f;
    float s_inc1 = 0.004f, s_inc2 = 0.009f;
    float s_decay = 0.997f;
    float s_fold = 2.5f;
    float s_vel = 1.0f;
    Resonator s_metal_filter;
    uint32_t rng = 98765;

    // Voice 2: Metallic Clang / Cymbal
    float h_phase[3] = {0.0f};
    float h_inc[3] = {0.0f};
    float h_env = 0.0f;
    float h_decay = 0.995f;
    float h_fold = 3.0f;
    float h_vel = 1.0f;
    Resonator h_bandpass;

    inline void trigger(int voice_idx, float vel) {
        if (voice_idx == 0) {
            k_vel = vel;
            k_env = vel;
            k_pitch_env = vel;
            k_phase = 0.0f;
        } else if (voice_idx == 1) {
            s_vel = vel;
            s_env = vel;
            s_phase1 = 0.0f;
            s_phase2 = 0.0f;
        } else {
            h_vel = vel;
            h_env = vel;
            h_phase[0] = h_phase[1] = h_phase[2] = 0.0f;
        }
    }

    inline void update_params(float p1_k, float p2_k, float p3_k, float p1_s, float p2_s, float p3_s, float p1_h, float p2_h, float p3_h) {
        // Kick: P1 = Base pitch & sweep depth; P2 = Decay (70ms to 1.8s); P3 = Wavefold drive
        float k_hz = 35.0f + p1_k * 65.0f;
        k_base_inc = k_hz * INV_FS;
        float k_dec_sec = 0.010f + p2_k * p2_k * 0.26f;
        k_decay = expf(-1.0f / (k_dec_sec * AUDIO_FS));
        k_fold = 1.0f + p3_k * 7.0f; // 1.0 to 8.0 fold intensity

        // Snare: P1 = Inharmonic ratio/tune; P2 = Decay (40ms to 850ms); P3 = Fold & Sizzle
        float s_f0 = 120.0f + p1_s * 250.0f;
        s_inc1 = s_f0 * INV_FS;
        s_inc2 = s_f0 * (1.618f + p1_s * 1.5f) * INV_FS; // Golden ratio inharmonic spread
        float s_dec_sec = 0.006f + p2_s * p2_s * 0.12f;
        s_decay = expf(-1.0f / (s_dec_sec * AUDIO_FS));
        s_fold = 1.0f + p3_s * 6.0f;
        s_metal_filter.set(1500.0f + p1_s * 3000.0f, 2.0f + p3_s * 4.0f, AUDIO_FS);

        // Clang: P1 = Frequency cluster; P2 = Decay (20ms to 1.1s); P3 = Fold & Resonance
        float h_f0 = 400.0f + p1_h * 1200.0f;
        h_inc[0] = h_f0 * INV_FS;
        h_inc[1] = h_f0 * 1.414f * INV_FS;
        h_inc[2] = h_f0 * 2.732f * INV_FS;
        float h_dec_sec = 0.003f + p2_h * p2_h * 0.16f;
        h_decay = expf(-1.0f / (h_dec_sec * AUDIO_FS));
        h_fold = 1.0f + p3_h * 7.0f;
        h_bandpass.set(3000.0f + p1_h * 5000.0f, 1.5f + p3_h * 3.5f, AUDIO_FS);
    }

    inline float process() {
        float out = 0.0f;

        // ── 1. Industrial Folded Kick ──
        if (k_env > 0.0005f) {
            float sweep = k_pitch_env * k_pitch_env * 280.0f * INV_FS;
            k_phase += k_base_inc + sweep;
            if (k_phase >= 1.0f) k_phase -= 1.0f;

            float raw = sinf(k_phase * TWO_PI);
            float fold_drive = k_fold * (1.0f + (k_vel - 1.0f) * 0.8f);
            float folded = wavefold(raw, fold_drive) * k_env;

            out += soft_clip(folded * 1.3f) * 0.85f;
            k_pitch_env *= 0.965f;
            k_env *= k_decay;
        }

        // ── 2. Inharmonic Folded Snare ──
        if (s_env > 0.0005f) {
            s_phase1 += s_inc1; if (s_phase1 >= 1.0f) s_phase1 -= 1.0f;
            s_phase2 += s_inc2; if (s_phase2 >= 1.0f) s_phase2 -= 1.0f;

            float tone1 = sinf(s_phase1 * TWO_PI);
            float tone2 = sinf(s_phase2 * TWO_PI);
            float folded = wavefold(tone1 + tone2 * 0.7f, s_fold);

            float white = rand_bipolar(rng);
            s_metal_filter.process(white * 0.3f + folded * 0.7f);

            out += soft_clip(s_metal_filter.bp * 1.5f) * s_env * s_vel * 0.75f;
            s_env *= s_decay;
        }

        // ── 3. Metallic Folded Clang ──
        if (h_env > 0.0005f) {
            for (int i = 0; i < 3; i++) {
                h_phase[i] += h_inc[i];
                if (h_phase[i] >= 1.0f) h_phase[i] -= 1.0f;
            }
            float cluster = (sinf(h_phase[0] * TWO_PI) +
                             sinf(h_phase[1] * TWO_PI) * 0.8f +
                             sinf(h_phase[2] * TWO_PI) * 0.6f) * 0.45f;
            float folded = wavefold(cluster, h_fold);
            h_bandpass.process(folded);

            out += h_bandpass.bp * h_env * h_vel * 0.70f;
            h_env *= h_decay;
        }

        return out;
    }

    inline void reset() {
        k_env = s_env = h_env = 0.0f;
        k_pitch_env = 0.0f;
        k_phase = s_phase1 = s_phase2 = 0.0f;
        h_phase[0] = h_phase[1] = h_phase[2] = 0.0f;
        s_metal_filter.reset();
        h_bandpass.reset();
    }
};

