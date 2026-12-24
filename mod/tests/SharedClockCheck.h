#pragma once

#include <algorithm>
#include <cstdint>

// Acceptance criteria for the manual shared-render probe, never a policy
// for opening or resetting a device in the player.
struct SharedClockCheck {
    std::uint64_t first{}, last{}, advances{}, lastAdvanceMs{}, maxGapMs{};
    bool sampled{}, reversed{};

    void Observe(std::uint64_t elapsedMs, std::uint64_t position) noexcept {
        if (!sampled) {
            first = last = position;
            sampled = true;
        } else if (position < last) {
            reversed = true;
        } else if (position > last) {
            maxGapMs = (std::max)(maxGapMs, elapsedMs - lastAdvanceMs);
            lastAdvanceMs = elapsedMs;
            last = position;
            ++advances;
        }
    }

    double PlayedMs(std::uint64_t frequency) const noexcept {
        return frequency ? (last - first) * 1000.0 / frequency : 0.0;
    }
    std::uint64_t LongestGapMs(std::uint64_t elapsedMs) const noexcept {
        return (std::max)(maxGapMs, elapsedMs - lastAdvanceMs);
    }
    bool Passed(std::uint64_t elapsedMs, std::uint64_t frequency, unsigned refills) const noexcept {
        const double playedMs = PlayedMs(frequency);
        return !reversed && elapsedMs >= 1200 && advances >= 10 && refills >= 5 &&
               LongestGapMs(elapsedMs) <= 300 && playedMs >= elapsedMs * 0.8 && playedMs <= elapsedMs * 1.2;
    }
};
