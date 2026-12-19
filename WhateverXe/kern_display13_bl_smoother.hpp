// Pure-integer quadratic ease-out PWM backlight smoother for Display13.
// Interpolates brightness writes at ~125 Hz (8 ms/tick) over ~176-224 ms.
// Handles rapid Fn-key bursts (e.g. corebrightnessd 10-step bursts in ~15 ms),
// continuous slider drags, immediate blackout (brightness == 0), panel power-off,
// and S0ix sleep/wake cleanly with zero floating-point math.
#ifndef KERN_DISPLAY13_BL_SMOOTHER_HPP
#define KERN_DISPLAY13_BL_SMOOTHER_HPP
#include <stdint.h>

namespace Display13BLSmoother {
static constexpr uint32_t TickMs = 8;        // 125 Hz
static constexpr uint32_t StepsNormal = 22;  // 176 ms smooth ease-out
static constexpr uint32_t StepsLarge = 28;   // 224 ms for large jumps (>16384)
static constexpr uint32_t SnapDelta = 4;     // skip timer for tiny delta

struct State {
    bool initialized {};
    bool panelOff {};
    bool active {};
    bool timerPending {};
    uint32_t from {};
    uint32_t current {};
    uint32_t target {};
    uint32_t step {};
    uint32_t totalSteps {};

    // Returns true if caller should write `brightness` immediately to 0xC8258.
    // Sets `needCancel` when an active timer should be cancelled outside c.lock.
    // Returns false if a smooth ramp was armed/updated; sets `needSchedule` when
    // caller should arm the delayed thread_call for TickMs.
    bool request(uint32_t brightness, bool allowSmooth, bool &needSchedule, bool &needCancel) {
        needSchedule = false;
        needCancel = false;
        if (!allowSmooth || !initialized || panelOff || brightness == 0 || brightness > 65535U) {
            if (active || timerPending) needCancel = true;
            active = false;
            timerPending = false;
            step = totalSteps = 0;
            if (brightness <= 65535U) {
                initialized = !panelOff;
                from = current = target = brightness;
            }
            return true;
        }
        if (active && brightness == target)
            return false;
        if (!active && brightness == current)
            return true;
        const uint32_t start = current;
        const uint32_t delta = (brightness > start) ? (brightness - start) : (start - brightness);
        if (delta <= SnapDelta) {
            if (active || timerPending) needCancel = true;
            active = false;
            timerPending = false;
            step = totalSteps = 0;
            from = current = target = brightness;
            return true;
        }
        from = start;
        target = brightness;
        step = 0;
        totalSteps = (delta > 16384U) ? StepsLarge : StepsNormal;
        active = true;
        if (!timerPending) {
            timerPending = true;
            needSchedule = true;
        }
        return false;
    }

    // Advance one tick. Returns true with `outLevel` when caller should write to
    // 0xC8258. `keepGoing` is true when caller should re-arm the delayed timer.
    bool tick(uint32_t &outLevel, bool &keepGoing) {
        keepGoing = false;
        if (!active || panelOff || !timerPending || totalSteps == 0) {
            active = false;
            timerPending = false;
            return false;
        }
        if (step < totalSteps) step++;
        if (step >= totalSteps) {
            outLevel = target;
            current = target;
            active = false;
            timerPending = false;
            return true;
        }
        // Quadratic ease-out: e(u) = 1 - (1 - u)^2 = (2*N*s - s^2) / N^2
        const uint64_t n = totalSteps;
        const uint64_t s = step;
        const uint64_t num = 2ULL * n * s - s * s;
        const uint64_t den = n * n;
        const int64_t diff = static_cast<int64_t>(target) - static_cast<int64_t>(from);
        int64_t next = static_cast<int64_t>(from) + (diff * static_cast<int64_t>(num)) / static_cast<int64_t>(den);
        if (next < 0) next = 0;
        if (next > 65535) next = 65535;
        outLevel = static_cast<uint32_t>(next);
        current = outLevel;
        timerPending = true;
        keepGoing = true;
        return true;
    }

    void abort() {
        active = false;
        timerPending = false;
        step = totalSteps = 0;
    }

    bool onPanelPower(bool poweredOn) {
        const bool wasPending = active || timerPending;
        active = false;
        timerPending = false;
        step = totalSteps = 0;
        panelOff = !poweredOn;
        initialized = false; // snap cleanly on first write after wake
        return wasPending;
    }
};
} // namespace Display13BLSmoother
#endif
