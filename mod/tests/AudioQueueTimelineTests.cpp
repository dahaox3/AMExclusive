#include "audio_v2/AudioQueueTimeline.h"
#include "audio_v2/PlaybackPacer.h"
#include "audio_v2/LocalPcmQueue.h"
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

using namespace ammod::audio_v2;
namespace {
int errors{};
void Check(bool ok, const char* label) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", label);
        ++errors;
    }
}
std::vector<unsigned> Capture(AudioQueueLedger& ledger, void* converter, unsigned size) {
    std::vector<unsigned> values;
    Check(ledger.ForEachKeptSlice(converter, size, [&](unsigned offset, unsigned frames) {
        for (unsigned i = 0; i < frames; ++i) values.push_back(offset + i);
        return true;
    }), "complete slice delivery");
    return values;
}

void TestTrim() {
    AudioQueueLedger l;
    int aq{}, dec{}, other{};
    l.OnQueueCreated(&aq, 48000, 0, 4, &dec);
    l.OnQueueEnqueue(&aq, 1, 0, 0, 0);
    l.OnQueueEnqueue(&aq, 1, 0, 1, 1);
    Check(Capture(l, &other, 3) == std::vector<unsigned>{0, 1, 2}, "unrelated decoder");
    Check(Capture(l, &dec, 8) == std::vector<unsigned>{0, 1, 2, 3, 5, 6},
          "trim respects preceding untrimmed buffer");
    l.OnQueueReset(&aq);
    for (int i = 0; i < 7; ++i) l.OnQueueEnqueue(&aq, 1, 0, 1, 1);
    Check(Capture(l, &dec, 30) == std::vector<unsigned>{
        1, 2, 5, 6, 9, 10, 13, 14, 17, 18, 21, 22, 25, 26, 28, 29},
        "more than four disjoint retained ranges and untracked tail");
    l.OnQueueReset(&aq);
    l.OnQueueEnqueue(&aq, 2, 9, 4, 2);
    Check(Capture(l, &dec, 2).empty(), "leading trim spans callbacks");
    Check(Capture(l, &dec, 4) == std::vector<unsigned>{2, 3}, "trimmed middle");
    Check(Capture(l, &dec, 5) == std::vector<unsigned>{0, 3, 4}, "trim end and following buffer");
    l.OnQueueEnqueue(&aq, 2, 3, 1, 1, 1); // 3 variable + 4 default
    Check(Capture(l, &dec, 7) == std::vector<unsigned>{1, 2, 3, 4, 5},
          "mixed variable and fixed packet descriptions");
    l.OnQueueEnqueue(&aq, 1, 0, 99, 99);
    Check(Capture(l, &dec, 4).empty(), "clamp invalid trim metadata");
    l.OnQueueEnqueue(&aq, 0, 0, 3, 0);
    Check(Capture(l, &dec, 4) == std::vector<unsigned>{3}, "unknown-length leading trim");
    l.OnQueueEnqueue(&aq, 1, 0, 4, 0);
    l.OnQueueReset(&aq);
    Check(Capture(l, &dec, 3).size() == 3, "reset discards old trim");
}

// A deterministic reference model exercises ordinary buffers, trims that
// span calls, and reads straddling multiple queue entries.
void TestTrimAgainstModel() {
    int aq{}, decoder{};
    AudioQueueLedger ledger;
    ledger.OnQueueCreated(&aq, 44100, 0, 1, &decoder);
    std::uint32_t seed = 0x1a93;
    const auto next = [&] { return seed = 1664525u * seed + 1013904223u; };
    for (int trial = 0; trial < 100; ++trial) {
        ledger.OnQueueReset(&aq);
        std::vector<unsigned> expected, actual;
        unsigned queued{}, consumed{};
        for (int i = 0; i < 100; ++i) {
            const unsigned size = 1 + next() % 47;
            const unsigned start = (next() % 3) ? 0u : next() % (size + 1);
            const unsigned end = (next() % 3) ? 0u : next() % (size - start + 1);
            ledger.OnQueueEnqueue(&aq, size, 0, start, end);
            for (unsigned j = start; j < size - end; ++j) expected.push_back(queued + j);
            queued += size;
            if ((next() % 3) == 0) {
                const auto take = std::min(queued - consumed, 1u + next() % 65);
                for (auto j : Capture(ledger, &decoder, take)) actual.push_back(consumed + j);
                consumed += take;
            }
        }
        for (auto j : Capture(ledger, &decoder, queued - consumed)) actual.push_back(consumed + j);
        Check(expected == actual, "retained frame order matches reference");
    }
}

void TestOwnership() {
    AudioQueueLedger l;
    int q1{}, q2{}, a{}, b{};
    void* owner{};
    AudioQueueConverterInfo info{};
    l.OnQueueCreated(&q1, 44100, 0, 1, &a);
    l.OnQueueCreated(&q2, 48000, 0, 1);
    {
        AudioQueueLedger::ScopedAqContext context(&q2);
        l.BindConverterToCurrentAq(&b);
    }
    l.OnQueueStarting(&q2);
    Check(l.IsStaleRebindAttempt(&b, &a), "reject older queue during start");
    l.OnQueueStarted(&q2, 12, owner);
    Check(owner == &b && l.IsConverterQueueStarted(&b), "bound started queue");
    l.OnQueuePaused(&q2, owner);
    l.OnQueueStarting(&q2);
    l.OnQueueStartFailed(&q2);
    Check(l.QueryConverterInfo(&b, info) && info.state == AudioQueueState::Paused,
          "failed restart restores the paused state");
    l.BindConverterToAq(&q2, &a);
    Check(!l.QueryConverterInfo(&b, info), "queue replacement unlinks old decoder");
    l.OnQueueStarted(&q1, 26, owner);
    Check(!owner, "reused decoder cannot start from previous queue");
    l.OnQueueDisposed(&q1, owner);
    Check(l.QueryConverterInfo(&a, info) && info.aq == &q2, "old teardown preserves new decoder");
    l.OnConverterDisposed(&a);
    Check(!l.QueryConverterInfo(&a, info), "decoder retirement");
}

void TestClock() {
    WasapiClockFeed feed;
    WasapiClockSnapshot snap{};
    snap.mediaGeneration = 5;
    snap.running = snap.positionValid = true;
    snap.sampleRate = snap.clockFrequency = 48000;
    snap.startQpc = snap.positionQpc = snap.qpcFrequency = 10'000'000;
    snap.positionTicks = 48000;
    snap.silencePrimeFrames = snap.clockGapTicks = 480;
    double heard{};
    Check(ComputeHeardSeconds(snap, snap.positionQpc, heard) && std::fabs(heard - 0.98) < 1e-9,
          "exclude start silence and clock gap exactly once");
    WasapiPumpClock clock;
    Check(PlaybackPacer::WasapiPeriodMs(3000 * PlaybackPacer::ms, false) == 10 &&
          PlaybackPacer::WasapiPeriodMs(449 * PlaybackPacer::ms, false) == 9 &&
          PlaybackPacer::WasapiPeriodMs(449 * PlaybackPacer::ms, true) == 10,
          "WASAPI has low-water rescue only");
    Check(clock.Period100ns(nullptr, 1, 11) == 110000 &&
          clock.Period100ns(nullptr, 2, 9) == 90000, "preserve ASIO pacing");
    feed.Publish(snap);
    Check(clock.Period100ns(&feed, snap.positionQpc, 9) == 96000, "WASAPI gentle refill");
    snap.silencePrimeFrames = snap.clockGapTicks = 0;
    for (int ppm : {-150, 150}) {
        ++snap.mediaGeneration;
        std::int64_t t = 0;
        const double ratio = 1.0 + ppm / 1e6;
        bool bounded = true;
        for (int i = 0; i < 360000; ++i) {
            snap.positionQpc = snap.startQpc + t;
            snap.positionTicks = static_cast<std::uint64_t>(std::llround(t * ratio * 48000 / 1e7));
            feed.Publish(snap);
            const auto period = clock.Period100ns(&feed, snap.positionQpc, 10);
            bounded = bounded && period >= 99800 && period <= 100200;
            t += period;
        }
        Check(bounded && std::fabs(t * ratio / 1e7 - 3600) < 0.001,
              "simulated one-hour +/-150 ppm tracking under 1 ms");
        ++snap.startQpc;
        snap.positionTicks = 0;
        feed.Publish(snap);
        Check(clock.Period100ns(&feed, snap.positionQpc, 10) == 100000,
              "same generation reopen resets the DAC phase");
    }
    feed.Clear();
    Check(feed.TryRead(snap) && !snap.running, "clear stale clock after release");
}
void TestResumeClock() {
    AudioQueueLedger ledger;
    WasapiClockFeed feed;
    AudioQueueClockSync sync(ledger, feed);
    using Timestamp = AudioQueueClockSync::AudioTimeStampView;
    int aq{}, decoder{};
    void* owner{};
    constexpr std::int64_t qpf = 10'000'000;
    constexpr unsigned tid = 1;
    double rate = 48000.0;
    const std::uint32_t rateSize = sizeof(rate), latencySize = sizeof(unsigned);
    WasapiClockSnapshot snap{};
    snap.running = snap.positionValid = true;
    snap.mediaGeneration = 83;
    snap.streamId = 100;
    snap.qpcFrequency = qpf;
    snap.sampleRate = snap.clockFrequency = 48000;
    snap.startQpc = snap.positionQpc = qpf;
    snap.positionTicks = 480;
    feed.Publish(snap);
    ledger.OnQueueCreated(&aq, rate, 0, 1, &decoder);
    ledger.SetConverterMediaGeneration(&decoder, snap.mediaGeneration);
    ledger.OnQueueStarted(&aq, qpf, owner);
    sync.OnQueueStarted(&aq, qpf);
    sync.OnGetProperty(&aq, 0x61717372, &rate, &rateSize, qpf, qpf, tid);
    std::uint32_t latency = 4000;
    sync.OnGetProperty(&aq, 0x7164746c, &latency, &latencySize, qpf, qpf, tid);
    Check(latency == 0, "running matched DAC removes artificial startup latency");
    Timestamp start{0, qpf, 1, 7};
    sync.OnGetCurrentTime(&aq, start, qpf, qpf, tid);
    Check(std::fabs(start.mSampleTime - 480) < 0.001, "warm start aligns to audible frames");
    Timestamp dev{480, qpf, 1, 7};
    sync.OnDeviceGetCurrentTime(&aq, dev, qpf, qpf);
    for (unsigned i = 1; i <= 300; ++i) {
        snap.positionQpc += qpf / 100;
        snap.positionTicks += 480;
        feed.Publish(snap);
        const double before = dev.mSampleTime;
        dev = {static_cast<double>(snap.positionTicks), static_cast<std::uint64_t>(snap.positionQpc), 1, 7};
        sync.OnDeviceGetCurrentTime(&aq, dev, snap.positionQpc, qpf);
        Check(dev.mSampleTime > before && std::fabs(dev.mSampleTime - before - 480) <= 4.81,
              "device projection is monotonic and bounded");
    }
    ledger.OnQueuePaused(&aq, owner);
    sync.OnQueuePaused(&aq, snap.positionQpc, qpf);
    const double paused = static_cast<double>(snap.positionTicks);
    feed.Clear();
    ++snap.streamId; // retained PCM, same generation, new client and position
    snap.startQpc = snap.positionQpc += qpf;
    snap.positionTicks = 96;
    feed.Publish(snap);
    ledger.OnQueueStarted(&aq, snap.startQpc, owner);
    sync.OnQueueStarted(&aq, snap.startQpc);
    sync.OnGetProperty(&aq, 0x7164746c, &latency, &latencySize, snap.startQpc, qpf, tid);
    Timestamp resume{paused, static_cast<std::uint64_t>(snap.startQpc), 1, 7};
    sync.OnGetCurrentTime(&aq, resume, snap.startQpc, qpf, tid);
    Check(std::fabs(resume.mSampleTime - (paused + 96)) < 0.001,
          "new WASAPI stream does not rewind retained PCM on resume");

    int next{}, second{};
    ledger.OnQueueCreated(&next, 96000, 0, 1, &second);
    ledger.SetConverterMediaGeneration(&second, 84);
    ledger.OnQueueStarted(&next, snap.startQpc, owner);
    sync.OnQueueStarted(&next, snap.startQpc);
    Timestamp successor{0, static_cast<std::uint64_t>(snap.startQpc), 1, 7};
    sync.OnGetCurrentTime(&next, successor, snap.startQpc, qpf, tid);
    Check(successor.mSampleTime == 0, "prefetch cannot borrow a prior generation clock");
    sync.SetEnabled(false);
    latency = 1250;
    sync.OnGetProperty(&aq, 0x7164746c, &latency, &latencySize, qpf, qpf, tid);
    dev = {456, 123, 1.02, 3};
    sync.OnDeviceGetCurrentTime(&aq, dev, qpf, qpf);
    Check(latency == 1250 && dev.mSampleTime == 456 && dev.mHostTime == 123 &&
          dev.mRateScalar == 1.02 && dev.mFlags == 3, "disabled sync leaves native data untouched");
}

void TestLocalReset() {
    LocalPcmQueue q;
    q.bytesPerFrame = sizeof(std::uint32_t);
    q.maximumBytes = 64;
    const std::uint32_t pcm[]{0x010203, 0x020304};
    std::uint32_t got[2]{};
    auto epoch = q.ResetEpoch();
    q.Push(pcm, sizeof(pcm), epoch);
    Check(!q.BeginOrEscalateReset() && q.HasPendingReset(), "first Reset defers EOF decision");
    Check(q.OnNewInputCandidate(epoch) == LocalPcmQueue::InputResetAction::DiscardStaleRace,
          "old callback cannot turn EOF into a seek");
    q.ClearPendingResetForEof();
    Check(q.Pop(got, 2) && std::memcmp(got, pcm, sizeof(pcm)) == 0, "Reset + Dispose preserves tail");
    q.Push(pcm, sizeof(pcm), q.ResetEpoch());
    q.BeginOrEscalateReset();
    epoch = q.ResetEpoch();
    Check(q.OnNewInputCandidate(epoch) == LocalPcmQueue::InputResetAction::CommitSeekAndAccept &&
          !q.sizeBytes && !q.IsActive(), "new input commits seek without promoting an inactive queue");
    q.BeginOrEscalateReset();
    q.Push(pcm, sizeof(pcm), epoch);
    Check(!q.sizeBytes && q.BeginOrEscalateReset() && !q.HasPendingReset(),
          "second Reset invalidates a concurrent push and retires the old timeline");
    q.Abandon();
    q.BeginOrEscalateReset();
    q.BeginOrEscalateReset();
    Check(q.OnNewInputCandidate(q.ResetEpoch()) == LocalPcmQueue::InputResetAction::DiscardStaleRace,
          "disposed queue stays abandoned");
}

void TestSnapshotPublication() {
    WasapiClockFeed feed;
    std::atomic<bool> done{};
    std::thread writer([&] {
        for (unsigned n = 1; n <= 100000; ++n) {
            WasapiClockSnapshot sample{};
            sample.streamId = n;
            sample.positionTicks = 2ull * n;
            sample.submittedFrames = 3ull * n;
            sample.sampleRate = n;
            feed.Publish(sample);
        }
        done.store(true);
    });
    bool consistent = true;
    do {
        WasapiClockSnapshot read{};
        if (feed.TryRead(read))
            consistent &= read.sampleRate == read.streamId && read.positionTicks == 2 * read.streamId &&
                          read.submittedFrames == 3 * read.streamId;
    } while (!done.load());
    writer.join();
    Check(consistent, "concurrent clock publication never tears");
}
} // namespace

int main() {
    TestTrim();
    TestTrimAgainstModel();
    TestOwnership();
    TestClock();
    TestResumeClock();
    TestLocalReset();
    TestSnapshotPublication();
    if (errors) return 1;
    std::puts("AudioQueue trim, ownership and hardware clock simulation passed");
}
