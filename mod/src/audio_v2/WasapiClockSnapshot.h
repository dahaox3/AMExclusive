#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <cstdint>

namespace ammod::audio_v2 {

// Read-only hardware playback clock snapshot published by WasapiExclusiveSink.
// Consumed strictly read-only by:
//   1. NativeAudioClientProxy's QPC deadline pump (gentle +/-0.2% crystal lock),
//   2. AudioQueueClockSync (projects true DAC heard time onto CoreMedia).
// Neither consumer ever mutates audio queues, bindings, or sink lifecycle.
struct WasapiClockSnapshot final {
    std::uint64_t mediaGeneration{};
    std::uint64_t streamId{}; // a retained generation may open a new device stream
    std::uint32_t sampleRate{};
    std::uint32_t bufferFrames{};
    std::uint64_t clockFrequency{};
    std::uint64_t positionTicks{};
    std::uint64_t clockGapTicks{};
    std::uint64_t silencePrimeFrames{};
    std::uint64_t submittedFrames{};
    std::int64_t positionQpc{};
    std::int64_t startQpc{};
    std::int64_t qpcFrequency{};
    std::uint32_t streamLatencyFrames{};
    bool running{};
    bool paused{};
    bool positionValid{};
    bool opening{};
};

// Computes the true media time (in seconds) heard at the physical DAC at nowQpc.
// Returns false if the snapshot does not represent an active or paused stream.
inline bool ComputeHeardSeconds(const WasapiClockSnapshot& snap,
                                std::int64_t nowQpc,
                                double& outHeardSec) noexcept {
    outHeardSec = 0.0;
    if ((!snap.running && !snap.paused) || snap.sampleRate == 0 ||
        snap.clockFrequency == 0 || snap.qpcFrequency <= 0) {
        return false;
    }

    double dacSec = 0.0;
    if (snap.positionValid) {
        const std::uint64_t playedTicks =
            snap.positionTicks > snap.clockGapTicks
                ? (snap.positionTicks - snap.clockGapTicks)
                : 0ull;
        dacSec = static_cast<double>(playedTicks) / static_cast<double>(snap.clockFrequency);
        if (snap.running && nowQpc > snap.positionQpc) {
            const double dt = static_cast<double>(nowQpc - snap.positionQpc) /
                              static_cast<double>(snap.qpcFrequency);
            // Bound extrapolation so a stalled/paused render thread cannot run away.
            dacSec += std::clamp(dt, 0.0, 0.25);
        }
    } else if (snap.running && snap.startQpc > 0 && nowQpc >= snap.startQpc) {
        const double dt = static_cast<double>(nowQpc - snap.startQpc) /
                          static_cast<double>(snap.qpcFrequency);
        dacSec = std::clamp(dt, 0.0, 0.25);
    }

    // IAudioClock::GetPosition() on WASAPI exclusive already accounts for the
    // DMA buffer currently queued ahead of the playback cursor (verified live:
    // submitted - pos == 1 buffer period). Only subtract any explicit leading
    // silence prime frame block (used on post-pause reopen).
    const double silenceSec =
        static_cast<double>(snap.silencePrimeFrames) / static_cast<double>(snap.sampleRate);
    outHeardSec = std::max(0.0, dacSec - silenceSec);
    return true;
}

// One publisher (render worker, or control thread before start/after join).
// A seqlock alone cannot make concurrent access to a plain struct race-free.
// Use lock-free words for the payload as well as the sequence counter.
class WasapiClockFeed final {
public:
    WasapiClockFeed() noexcept = default;
    WasapiClockFeed(const WasapiClockFeed&) = delete;
    WasapiClockFeed& operator=(const WasapiClockFeed&) = delete;

    void Publish(const WasapiClockSnapshot& snapshot) noexcept {
        const auto seq = seq_.load(std::memory_order_relaxed);
        seq_.store(seq + 1u, std::memory_order_release);
        std::atomic_thread_fence(std::memory_order_acq_rel);
        const auto words = std::bit_cast<Words>(snapshot);
        for (std::size_t i = 0; i < words.size(); ++i)
            snapshot_[i].store(words[i], std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        seq_.store(seq + 2u, std::memory_order_release);
    }

    bool TryRead(WasapiClockSnapshot& out) const noexcept {
        for (int attempt = 0; attempt < 8; ++attempt) {
            const auto s1 = seq_.load(std::memory_order_acquire);
            if ((s1 & 1u) != 0u) continue;
            Words copy{};
            for (std::size_t i = 0; i < copy.size(); ++i)
                copy[i] = snapshot_[i].load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            const auto s2 = seq_.load(std::memory_order_acquire);
            if (s1 == s2) {
                out = std::bit_cast<WasapiClockSnapshot>(copy);
                return true;
            }
        }
        return false;
    }

    void Clear() noexcept {
        Publish(WasapiClockSnapshot{});
    }

private:
    std::atomic<std::uint64_t> seq_{0};
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(sizeof(WasapiClockSnapshot) == 96); // no padding in the x64 payload
    using Words = std::array<std::uint64_t, sizeof(WasapiClockSnapshot) / sizeof(std::uint64_t)>;
    std::array<std::atomic<std::uint64_t>, std::tuple_size_v<Words>> snapshot_{};
};

// WASAPI follows the DAC's crystal. The owner calls this once per 10 ms
// of software audio. The caller keeps the deadline in 100 ns units, so the
// fractional correction is preserved without changing any PCM samples.
class WasapiPumpClock final {
public:
    std::int64_t Period100ns(const WasapiClockFeed* feed, std::int64_t nowQpc,
                             std::uint32_t requestedMs) noexcept {
        if (!feed) {
            tracking_ = false;
            return std::clamp(requestedMs, 8u, 12u) * 10'000LL;
        }
        if (requestedMs < 10) {
            tracking_ = false;
            return 96'000; // gentle low-water rescue
        }
        WasapiClockSnapshot snap{};
        double heard{};
        if (!feed->TryRead(snap) || !snap.running || !snap.positionValid ||
            !ComputeHeardSeconds(snap, nowQpc, heard)) {
            tracking_ = false;
            return 100'000;
        }
        if (!tracking_ || generation_ != snap.mediaGeneration || startQpc_ != snap.startQpc) {
            tracking_ = true;
            generation_ = snap.mediaGeneration;
            startQpc_ = snap.startQpc;
            baseHeard_ = heard;
            quanta_ = 0;
        }
        const double error = static_cast<double>(quanta_++) * 0.010 - (heard - baseHeard_);
        // A positive error means the software pump is early. Nudge by at
        // most 20 microseconds per quantum (+/-0.2 percent).
        return 100'000 + static_cast<std::int64_t>(std::clamp(error * 200'000.0, -200.0, 200.0));
    }

private:
    bool tracking_{};
    std::uint64_t generation_{}, quanta_{};
    std::int64_t startQpc_{};
    double baseHeard_{};
};

} // namespace ammod::audio_v2
