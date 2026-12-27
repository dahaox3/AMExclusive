#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

namespace ammod::audio_v2 {

struct LocalPcmQueue {
    std::mutex mutex;
    std::vector<std::uint8_t> storage;
    std::size_t readOffset{};
    std::size_t writeOffset{};
    std::size_t sizeBytes{};
    std::uint32_t sampleRate{};
    std::uint32_t channels{};
    std::uint32_t bitsPerChannel{};
    std::uint32_t bytesPerFrame{};
    std::uint32_t formatFlags{};
    std::size_t maximumBytes{};
    std::size_t hardMaximumBytes{512ULL * 1024ULL * 1024ULL};
    bool active{};
    bool abandoned{};
    bool pendingReset{};
    std::uint64_t resetEpoch{};
    std::uint64_t capturedFrames{};
    std::uint64_t consumedFrames{};
    std::uint64_t droppedFrames{};
    std::uint64_t underrunFrames{};

    void Push(const void* data, std::size_t byteCount, std::uint64_t inputEpoch) {
        if (!data || !byteCount || !bytesPerFrame || byteCount % bytesPerFrame != 0) return;
        std::lock_guard lock(mutex);
        // A seek may have arrived after OnNewInputCandidate released the
        // mutex to retire the old media generation.
        if (abandoned || resetEpoch != inputEpoch) return;
        if (storage.empty() && maximumBytes) storage.resize(maximumBytes);
        if (storage.empty() || byteCount > hardMaximumBytes) {
            droppedFrames += byteCount / bytesPerFrame;
            return;
        }
        const auto requiredBytes = sizeBytes + byteCount;
        if (requiredBytes > storage.size() && requiredBytes <= hardMaximumBytes) {
            const auto doubled = storage.size() <= hardMaximumBytes / 2
                ? storage.size() * 2 : hardMaximumBytes;
            const auto expandedSize = std::min(hardMaximumBytes,
                std::max(requiredBytes, doubled));
            try {
                std::vector<std::uint8_t> expanded(expandedSize);
                if (sizeBytes) {
                    const auto firstPart = std::min(sizeBytes, storage.size() - readOffset);
                    std::memcpy(expanded.data(), storage.data() + readOffset, firstPart);
                    if (firstPart < sizeBytes) {
                        std::memcpy(expanded.data() + firstPart, storage.data(),
                                    sizeBytes - firstPart);
                    }
                }
                storage.swap(expanded);
                readOffset = 0;
                writeOffset = sizeBytes;
            } catch (const std::bad_alloc&) {
                droppedFrames += byteCount / bytesPerFrame;
                return;
            }
        }
        if (abandoned || sizeBytes + byteCount > storage.size()) {
            droppedFrames += byteCount / bytesPerFrame;
            return;
        }
        const auto* first = static_cast<const std::uint8_t*>(data);
        const auto firstPart = std::min(byteCount, storage.size() - writeOffset);
        std::memcpy(storage.data() + writeOffset, first, firstPart);
        if (firstPart < byteCount) {
            std::memcpy(storage.data(), first + firstPart, byteCount - firstPart);
        }
        writeOffset = (writeOffset + byteCount) % storage.size();
        sizeBytes += byteCount;
        capturedFrames += byteCount / bytesPerFrame;
    }

    bool Pop(void* destination, std::uint32_t frames,
             std::uint32_t* copiedFrameCount = nullptr) {
        if (!destination || !frames || !bytesPerFrame) return false;
        const auto requestedBytes = static_cast<std::size_t>(frames) * bytesPerFrame;
        std::lock_guard lock(mutex);
        const auto copiedBytes = std::min(requestedBytes, sizeBytes);
        auto* output = static_cast<std::uint8_t*>(destination);
        if (copiedBytes) {
            const auto firstPart = std::min(copiedBytes, storage.size() - readOffset);
            std::memcpy(output, storage.data() + readOffset, firstPart);
            if (firstPart < copiedBytes) {
                std::memcpy(output + firstPart, storage.data(), copiedBytes - firstPart);
            }
            readOffset = (readOffset + copiedBytes) % storage.size();
            sizeBytes -= copiedBytes;
        }
        const auto copiedFrames = static_cast<std::uint32_t>(copiedBytes / bytesPerFrame);
        if (copiedBytes < requestedBytes) {
            std::memset(output + copiedBytes, 0, requestedBytes - copiedBytes);
            underrunFrames += (requestedBytes - copiedBytes) / bytesPerFrame;
        }
        consumedFrames += copiedFrames;
        if (copiedFrameCount) *copiedFrameCount = copiedFrames;
        return copiedBytes == requestedBytes;
    }

    enum class InputResetAction {
        None,
        DiscardStaleRace,
        CommitSeekAndAccept,
    };

    bool IsActive() {
        std::lock_guard lock(mutex);
        return active;
    }

    bool HasPendingReset() {
        std::lock_guard lock(mutex);
        return pendingReset;
    }

    std::uint64_t ResetEpoch() {
        std::lock_guard lock(mutex);
        return resetEpoch;
    }

    // Defer classification of the first local AudioConverterReset: natural EOF
    // immediately follows Reset with Dispose (which clears pendingReset and
    // drains/seals the terminal tail), whereas local seek/reuse either issues a
    // second Reset or feeds new PCM into the same converter. Preserves `active`
    // so an inactive prefetched queue is never prematurely promoted.
    bool BeginOrEscalateReset() {
        std::lock_guard lock(mutex);
        if (abandoned) return false;
        ++resetEpoch;
        if (pendingReset) {
            pendingReset = false;
            readOffset = 0;
            writeOffset = 0;
            sizeBytes = 0;
            return true;
        }
        pendingReset = true;
        return false;
    }

    InputResetAction OnNewInputCandidate(std::uint64_t preInputResetEpoch) {
        std::lock_guard lock(mutex);
        if (abandoned || resetEpoch != preInputResetEpoch) {
            return InputResetAction::DiscardStaleRace;
        }
        if (pendingReset) {
            pendingReset = false;
            readOffset = 0;
            writeOffset = 0;
            sizeBytes = 0;
            return InputResetAction::CommitSeekAndAccept;
        }
        return InputResetAction::None;
    }

    void ClearPendingResetForEof() {
        std::lock_guard lock(mutex);
        pendingReset = false;
    }

    void Abandon() {
        std::lock_guard lock(mutex);
        ++resetEpoch;
        active = false;
        abandoned = true;
        pendingReset = false;
        readOffset = 0;
        writeOffset = 0;
        sizeBytes = 0;
    }
};

} // namespace ammod::audio_v2
