#pragma once
#include <Arduino.h>
#include <math.h>

// ═════════════════════════════════════════════════════════════════════════════
//  GRIDS SEQUENCER & RHYTHMIC MAPS (Mutable Instruments Grids Inspired)
// ═════════════════════════════════════════════════════════════════════════════

const uint8_t k_map[4][16] = {
    {255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0},
    {255, 0, 0, 150, 0, 0, 200, 0, 255, 0, 100, 0, 0, 0, 200, 0},
    {255, 0, 150, 0, 200, 0, 0, 150, 255, 0, 0, 0, 200, 100, 0, 50},
    {255, 0, 0, 0, 0, 0, 0, 0, 255, 0, 0, 100, 0, 0, 0, 0}
};

const uint8_t s_map[4][16] = {
    {0, 0, 0, 0, 255, 0, 0, 0, 0, 0, 0, 0, 255, 0, 0, 0},
    {0, 0, 0, 0, 255, 0, 0, 150, 0, 100, 0, 0, 255, 0, 150, 0},
    {0, 0, 100, 0, 255, 0, 100, 0, 0, 0, 100, 0, 255, 0, 0, 150},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 0, 0, 0}
};

const uint8_t h_map[4][16] = {
    {255, 0, 200, 0, 255, 0, 200, 0, 255, 0, 200, 0, 255, 0, 200, 0},
    {200, 100, 255, 100, 200, 100, 255, 100, 200, 100, 255, 100, 200, 100, 255, 100},
    {0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0},
    {255, 50, 150, 100, 255, 50, 150, 100, 255, 50, 150, 100, 255, 50, 150, 100}
};

const int scales[4][7] = {
    {0, 3, 5, 7, 10, 12, 15}, // Minor Pentatonic
    {0, 2, 3, 5, 7,  9, 10},  // Dorian
    {0, 1, 3, 5, 7,  8, 10},  // Phrygian
    {0, 7, 12, 19, 0, 7, 12}  // Fifths
};

inline float get_grids_prob(const uint8_t map[4][16], float x, int step) {
    float x_scaled = x * 3.0f;
    int idx = (int)x_scaled;
    float frac = x_scaled - idx;
    if (idx >= 3) return map[3][step] * (1.0f / 255.0f);
    float val1 = map[idx][step] * (1.0f / 255.0f);
    float val2 = map[idx + 1][step] * (1.0f / 255.0f);
    return val1 * (1.0f - frac) + val2 * frac;
}

struct GridsSequencer {
    volatile int step = 15;
    volatile uint8_t fill_steps = 0;
    volatile uint32_t last_clock_time = 0;
    volatile uint32_t clock_period_ms = 0;

    inline void on_clock_pulse(uint32_t now_ms) {
        if (last_clock_time > 0) {
            uint32_t diff = now_ms - last_clock_time;
            if (clock_period_ms == 0) clock_period_ms = diff;
            else clock_period_ms = (clock_period_ms * 3 + diff) / 4; // Smooth jitter
        }
        last_clock_time = now_ms;
        step = (step + 1) & 15;
    }

    inline void trigger_fill() {
        fill_steps = 4; // 4-step quantized maximum density fill
    }

    inline void reset() {
        step = 15;
        fill_steps = 0;
        last_clock_time = 0;
        clock_period_ms = 0;
    }
};
