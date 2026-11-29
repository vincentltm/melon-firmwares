#pragma once
#include <Arduino.h>
#include <math.h>

#ifndef TWO_PI
#define TWO_PI 6.283185307179586f
#endif

// Audio sample rate constant for Drums 2.0
constexpr float AUDIO_FS = 44100.0f;
constexpr float INV_FS   = 1.0f / AUDIO_FS;

// Fast 32-bit xorshift RNG (independent and thread-safe)
inline uint32_t fast_rand32(uint32_t &state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

// Generates uniform white noise in [-1.0, 1.0]
inline float rand_bipolar(uint32_t &state) {
    uint32_t r = fast_rand32(state);
    return ((float)(r >> 8) * (1.0f / 8388608.0f) - 1.0f);
}

// ── 4-Point Cubic Hermite Spline Interpolation ──
inline float hermite4(float y0, float y1, float y2, float y3, float t) {
    float c0 = y1;
    float c1 = 0.5f * (y2 - y0);
    float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * t + c2) * t + c1) * t + c0;
}

// ── PolyBLEP Anti-Aliasing for Hard Steps ──
inline float poly_blep(float t, float dt) {
    if (t < dt) {
        t /= dt;
        return t + t - t * t - 1.0f;
    } else if (t > 1.0f - dt) {
        t = (t - 1.0f) / dt;
        return t * t + t + t + 1.0f;
    }
    return 0.0f;
}

// ── Asymmetrical Warm Saturation (Tube/Diode style: produces even & odd harmonics) ──
inline float asym_sat(float x, float drive = 1.0f) {
    x *= drive;
    if (x > 0.0f) {
        return x / (1.0f + x);
    } else {
        float ax = -x;
        return -ax / (1.0f + ax * 1.4f);
    }
}

// ── Fast Soft Clipper ──
inline float soft_clip(float x) {
    if (x > 3.0f) return 1.0f;
    if (x < -3.0f) return -1.0f;
    return x * (27.0f + x * x) / (27.0f + 9.0f * x * x);
}

// ── West-Coast Multi-Stage Wavefolder (Buchla / Lockhart Style) ──
inline float wavefold(float x, float fold) {
    float in = x * fold;
    // Sinusoidal fold with slight asymmetric bias produces aggressive metallic harmonics
    return sinf(in) * 0.85f + asym_sat(in * 0.35f, 1.0f) * 0.15f;
}

// ── Exact Cytomic Simper SVF (State Variable Filter) ──
struct Resonator {
    float g = 0.0f, R = 1.0f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
    float ic1eq = 0.0f, ic2eq = 0.0f;
    float bp = 0.0f, lp = 0.0f, hp = 0.0f;

    inline void set(float f0, float Q, float fs = AUDIO_FS) {
        if (f0 < 10.0f) f0 = 10.0f;
        if (f0 > fs * 0.48f) f0 = fs * 0.48f;
        if (Q < 0.1f) Q = 0.1f;
        float wc = 2.0f * PI * f0 / fs;
        g = tanf(wc * 0.5f);
        R = 1.0f / Q;
        a1 = 1.0f / (1.0f + g * (g + R));
        a2 = g * a1;
        a3 = g * a2;
    }

    inline void process(float in) {
        float v3 = in - ic2eq;
        float v1 = a1 * ic1eq + a2 * v3;
        float v2 = ic2eq + a2 * ic1eq + a3 * v3;
        ic1eq = 2.0f * v1 - ic1eq;
        ic2eq = 2.0f * v2 - ic2eq;
        bp = v1;
        lp = v2;
        hp = in - R * v1 - v2;
    }

    inline void reset() {
        ic1eq = 0.0f;
        ic2eq = 0.0f;
        bp = lp = hp = 0.0f;
    }
};

// ── DC Blocker (One-pole highpass) ──
struct DCBlocker {
    float x1 = 0.0f;
    float y1 = 0.0f;

    inline float process(float in, float r = 0.995f) {
        y1 = in - x1 + r * y1;
        x1 = in;
        return y1;
    }

    inline void reset() {
        x1 = 0.0f;
        y1 = 0.0f;
    }
};

// ── One-pole Lowpass Filter / Smoother ──
struct OnePoleLP {
    float state = 0.0f;
    inline float process(float in, float coeff) {
        state += coeff * (in - state);
        return state;
    }
    inline void reset(float val = 0.0f) { state = val; }
};
