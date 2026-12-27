#pragma once

#include <algorithm>
#include <cstdint>

namespace ammod::audio_v2 {

// All clock values are durations in 100 ns units. Count consumed software
// frames and actual output frames separately. Read-ahead is not elapsed time.
struct PlaybackPacer final {
    static constexpr std::int64_t second = 10'000'000;
    static constexpr std::int64_t ms = 10'000;

    static constexpr std::int64_t Time(std::uint64_t frames, std::uint32_t rate) noexcept {
        if (!rate) return 0;
        return static_cast<std::int64_t>(frames / rate) * second +
               static_cast<std::int64_t>(frames % rate) * second / rate;
    }

    static constexpr std::int64_t Lead(std::uint64_t submitted, std::uint32_t rate,
                                      std::uint32_t latency, std::int64_t native) noexcept {
        return Time(submitted > latency ? submitted - latency : 0, rate) - native;
    }

    // 9 requests a 9.6 ms WASAPI refill quantum. ASIO uses its own pacing.
    static constexpr std::uint32_t WasapiPeriodMs(std::int64_t queued, bool draining) noexcept {
        return !draining && queued < 450 * ms ? 9u : 10u;
    }

    static constexpr std::uint32_t PeriodMs(std::int64_t lead, std::int64_t queued,
                                            bool pressure, bool draining,
                                            std::int64_t devicePeriod) noexcept {
        if (draining) return 10;
        // Absolute deadlines keep the common path at real time. Still reserve
        // room for an incoming decoder burst and prevent starvation. Never
        // chase a queue target at the expense of seconds of clock phase.
        if (pressure || queued > 2000 * ms) return 11;
        if (queued < 150 * ms) return 9;
        const auto tolerance = (std::max)(15 * ms, devicePeriod);
        if (lead > tolerance) return 9;
        if (lead < -tolerance && queued >= 300 * ms) return 11;
        return 10;
    }
};

// Anchor recurring waits to an accumulated deadline. Ignore a missed interval
// after a long stall instead of bursting callbacks or inventing PCM.
class PumpDeadline final {
public:
    std::int64_t Wait100ns(std::int64_t now, std::uint32_t periodMs) noexcept {
        return WaitForPeriod(now, std::clamp(periodMs, 8u, 12u) * PlaybackPacer::ms);
    }

    std::int64_t WaitForPeriod(std::int64_t now, std::int64_t period) noexcept {
        if (!next_ || now >= next_ + period) next_ = now;
        next_ += period;
        return (std::max)(PlaybackPacer::ms, next_ - now);
    }
private:
    std::int64_t next_{};
};

} // namespace ammod::audio_v2
