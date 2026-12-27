#include "audio_v2/AudioCoreRuntime.h"
#include "SettingsRestartPolicy.h"
#include "TrackSelectionGesture.h"
#include <cstdio>
#include <cstdlib>
#include <utility>

void Check(bool condition, const char* label) {
    if (!condition) { std::fprintf(stderr, "FAIL: %s\n", label); std::exit(1); }
}

namespace ammod::audio_v2 {
// A hardware-free endpoint for replaying the production activation path. Read
// one real PCM packet so a successful bind alone cannot satisfy this test.
class CaptureEndpoint final : public IPlaybackSink {
public:
    HRESULT Open(const WasapiSinkConfig& config) noexcept override {
        format = config.format;
        endpoint = config.endpointId;
        state = WasapiSinkState::Open;
        return S_OK;
    }
    HRESULT Start(IIntegerPcmSource& source) noexcept override {
        bool eof{};
        std::uint32_t count{};
        if (source.Prepare(2) != S_OK || source.Fill(stereo.data(), 2, count, eof) != S_OK || count != 2)
            return E_FAIL;
        state = WasapiSinkState::Running;
        return S_OK;
    }
    HRESULT DrainAndClose() noexcept override { Close(); return drainResult; }
    HRESULT drainResult{S_OK};
    void Stop() noexcept override { state = WasapiSinkState::Open; }
    void Close() noexcept override { state = WasapiSinkState::Closed; }
    WasapiSinkState State() const noexcept override { return state; }
    WasapiSinkStats Stats() const noexcept override { return {}; }
    const PcmFormat& Format() const noexcept override { return format; }
    std::uint32_t BufferFrames() const noexcept override { return 2; }
    bool WaitingForSource() const noexcept override { return false; }
    bool EndOfStreamSubmitted() const noexcept override { return false; }
    bool EndOfStreamComplete() const noexcept override { return false; }
    void SetResumeBlocked(bool) noexcept override {}
    std::array<std::int32_t, 4> stereo{};
    std::wstring endpoint;
private:
    PcmFormat format{};
    WasapiSinkState state{WasapiSinkState::Closed};
};

struct AudioCoreRuntimeRegression {
    static void Register(AudioCoreRuntime& r, void* converter, unsigned rate = 96000,
                         std::uint16_t bits = 24, std::uint64_t observation = 1,
                         std::uint32_t encodedFormat = 0x616c6163) {
        ConverterRegistration item{};
        item.converter = converter;
        item.outputFormat = {rate, 2, bits, bits, PcmEncoding::SignedInteger, true, bits};
        item.sourceBitDepth = bits;
        item.encodedFormat = encodedFormat;
        item.observationId = observation;
        item.mediaGeneration = 1;
        Check(r.registry_.Register(item), "register decoder");
    }
    static void Bind(AudioCoreRuntime& r, void* converter, unsigned rate = 96000) {
        r.uiEnabled_.store(true);
        r.graphUnit_ = reinterpret_cast<void*>(0x2000);
        r.graphConverter_ = converter;
        r.graphRate_ = rate; r.graphChannels_ = 2; r.graphSourceBits_ = 24;
        r.graphObservationId_ = 1;
        r.TryBindGraphLocked();
        Check(r.graphBound_, "capture bound without acquiring audio hardware");
    }
    static void Drain(AudioCoreRuntime& r, void* converter) {
        ConverterRegistrationSnapshot snapshot{};
        Check(r.registry_.Snapshot(converter, snapshot), "drain registration exists");
        r.endOfStreamDrainPending_ = true;
        r.endOfStreamDrainConverter_ = converter;
        r.endOfStreamDrainRegistration_ = snapshot.registrationId;
        r.endOfStreamDrainLastTick_ = GetTickCount64();
        r.endOfStreamDrainRemainingMs_ = 0; // deterministically expire a missing EOF
    }
    static void Pcm(AudioCoreRuntime& r, void* converter, unsigned rate) {
        const float samples[]{0.25f, -0.25f, 0.5f, -0.5f};
        const ApplePcmFormatView format{kAppleLinearPcm, kAppleFormatFlagIsFloat,
                                      8, 1, 8, 2, 32, rate};
        const ApplePcmBufferView buffer{2, sizeof(samples), samples};
        Check(r.OnPcmOutput(converter, format, {1, &buffer}, 2), "capture known PCM frames");
    }
    static void VerifyFirstSamples(AudioCoreRuntime& r, CaptureEndpoint& output,
                                   unsigned rate, unsigned bits, bool resumeFromPause = false) {
        auto& c = r.coordinator_;
        c.sink_.store(&output);
        r.callbacks_.prepareNativeHandoff = [](void*, void*) noexcept { return S_OK; };
        r.callbacks_.nativeHandoffPreservesScheduling = true;
        std::array<float, kMaxBlockSamples> pcm{};
        for (unsigned n = 0; n < 3; ++n)
            Check(c.PushP0Interleaved(2 + n * kMaxBlockFrames, pcm.data(), kMaxBlockFrames, false, false),
                  "prebuffer following the two known frames");
        if (resumeFromPause) {
            r.TryActivateLocked();
            Check(r.userPauseIntent_ && c.Phase() == AudioCoreGatePhase::Capturing &&
                  output.State() == WasapiSinkState::Closed,
                  "a fully buffered first song stays silent until resumed");
            r.OnTransportPlaybackState(2, true, 42);
        }
        r.TryActivateLocked();
        Check(c.Phase() == AudioCoreGatePhase::Active && output.Format().sampleRate == rate &&
              output.Format().sourceValidBits == bits &&
              output.stereo == std::array<std::int32_t, 4>{0x20000000, -0x20000000, 0x40000000, -0x40000000},
              "endpoint receives the correct source format and first stereo samples");
    }
    static void FirstPlayWithLateDecoder() {
        const auto parent = reinterpret_cast<void*>(0x5100);
        const auto child = reinterpret_cast<void*>(0x5200);
        const auto probe = reinterpret_cast<void*>(0x5300);
        const auto decoder = reinterpret_cast<void*>(0x5400);
        const auto client = reinterpret_cast<void*>(0x5500);
        const auto other = reinterpret_cast<void*>(0x5600);
        // On first Play, an AAC probe disappears before the child knows its
        // format. Only the parent starts. The ALAC cookie and its descriptor
        // arrive later, without a second Initialize or Start.
        const auto start = [&](AudioCoreRuntime& r, unsigned rate, void* started) {
            r.uiEnabled_.store(true);
            Register(r, probe, rate, 32, 1, 0x71616163);
            r.OnConverterDisposed(probe);
            r.OnAudioUnitInitialized(parent, nullptr, 44100, 2,
                                     rate == 44100 ? 0 : 32, rate == 44100 ? 1 : 2);
            r.OnAudioUnitInitialized(child, nullptr, rate, 2, 0);
            r.OnAudioUnitStarted(started);
            r.OnNativeClientStarted(client, S_OK);
            const ApplePcmFormatView qlac{0x716c6163, 0, 0, 4096, 0, 2, 0, rate};
            const ApplePcmFormatView pcm{kAppleLinearPcm, 0x29, 4, 1, 4, 2, 32, rate};
            r.OnConverterCreated(probe, qlac, pcm, rate == 44100 ? 4 : 5);
            Check(r.IsConverterRegistered(probe), "register first-play QLAC probe");
            r.OnConverterDisposed(probe);
            Check(!r.BoundConverter(), "transient first-play probes cannot capture");
        };
        const auto refresh = [&](AudioCoreRuntime& r, unsigned rate, unsigned bits, void* handle) {
            const ApplePcmFormatView alac{0x616c6163, 1, 0, 4096, 0, 2, 0, rate};
            const ApplePcmFormatView pcm{kAppleLinearPcm, 0x29, 4, 1, 4, 2, 32, rate};
            r.OnConverterSourcePrecision(decoder, bits, rate, 2);
            r.OnConverterCreated(handle, alac, pcm, rate == 44100 ? 5 : 6, true);
        };
        for (const auto [rate, bits] : {std::pair{44100u, 16u}, std::pair{44100u, 24u},
                                       std::pair{48000u, 24u}}) {
            CaptureEndpoint output;
            AudioCoreRuntime r;
            start(r, rate, parent);
            refresh(r, rate, bits, decoder);
            Check(r.BoundConverter() == decoder && r.graphStarted_ &&
                  r.graphOutputUnit_ == parent && r.graphUnit_ == child,
                  "first Play retains parent Start and binds the late ALAC decoder");
            Pcm(r, decoder, rate);
            VerifyFirstSamples(r, output, rate, bits);
        }
        {
            CaptureEndpoint output;
            AudioCoreRuntime r;
            start(r, 44100, other);
            refresh(r, 44100, 16, decoder);
            Check(!r.BoundConverter() && !r.graphStarted_,
                  "an unrelated Start does not authorize a late decoder");
            r.OnAudioUnitStarted(parent);
            Check(r.BoundConverter() == decoder, "a matching parent can also start after refresh");
            r.OnTransportPlaybackState(1, false, 42);
            Pcm(r, decoder, 44100);
            VerifyFirstSamples(r, output, 44100, 16, true);
        }
        enum class Cancel { Stop, Teardown, Skip, Seek, OtherHandle, OtherRate, Ambiguous, Reused };
        for (auto reason : {Cancel::Stop, Cancel::Teardown, Cancel::Skip, Cancel::Seek,
                            Cancel::OtherHandle, Cancel::OtherRate, Cancel::Ambiguous, Cancel::Reused}) {
            AudioCoreRuntime r;
            start(r, 48000, parent);
            switch (reason) {
            case Cancel::Stop: r.OnAudioUnitStopped(parent); break;
            case Cancel::Teardown: r.OnAudioUnitUninitialized(child); break;
            case Cancel::Skip: r.OnTransportSkipArm(1); r.OnTransportSkip(1); break;
            case Cancel::Seek: r.OnTransportSeekBegin(1); break;
            case Cancel::Ambiguous: Register(r, other, 48000, 24, 5); break;
            case Cancel::OtherHandle:
            case Cancel::OtherRate:
            case Cancel::Reused: break;
            }
            if (reason == Cancel::Reused) {
                r.OnConverterSourcePrecision(decoder, 24, 48000, 2);
                r.OnConverterDisposed(decoder);
                const ApplePcmFormatView alac{0x616c6163, 1, 0, 4096, 0, 2, 0, 48000};
                const ApplePcmFormatView pcm{kAppleLinearPcm, 0x29, 4, 1, 4, 2, 32, 48000};
                r.OnConverterCreated(decoder, alac, pcm, 6, true);
            } else {
                refresh(r, reason == Cancel::OtherRate ? 44100 : 48000, 24,
                        reason == Cancel::OtherHandle ? other : decoder);
            }
            Check(!r.BoundConverter(), "cancelled, ambiguous or unrelated late decoder stays unbound");
        }
    }
    static void CrossThreadPrecision() {
        const auto decoder = reinterpret_cast<void*>(0x4100);
        const auto other = reinterpret_cast<void*>(0x4200);
        const auto child = reinterpret_cast<void*>(0x2000);
        const auto parent = reinterpret_cast<void*>(0x4300);
        const auto client = reinterpret_cast<void*>(0x4400);
        // Five 44.1 kHz initializations shared the same stale 24-bit hint.
        // Apple supplied precision before registering the live ALAC decoder.
        for (unsigned observation : {60u, 64u, 68u, 72u, 76u}) {
            CaptureEndpoint output;
            AudioCoreRuntime r;
            r.uiEnabled_.store(true);
            const unsigned bits = observation == 64 ? 24u : 16u;
            const ApplePcmFormatView alac{0x616c6163, 1, 0, 4096, 0, 2, 0, 44100};
            const ApplePcmFormatView pcm{kAppleLinearPcm, 0x29, 4, 1, 4, 2, 32, 44100};
            r.OnAudioUnitInitialized(parent, nullptr, 44100, 2, 0, observation - 2);
            r.OnConverterSourcePrecision(decoder, bits, 44100, 2);
            r.OnConverterCreated(decoder, alac, pcm, observation, true);
            r.OnAudioUnitInitialized(child, nullptr, 44100, 2, 24, 52, true);
            r.OnAudioUnitStarted(parent);
            r.OnNativeClientStarted(client, S_OK);
            Check(r.BoundConverter() == decoder && r.graphObservationId_ == observation,
                  "live ALAC observation replaces a stale cross-thread cookie");
            Pcm(r, decoder, 44100);
            VerifyFirstSamples(r, output, 44100, bits);
        }
        {
            AudioCoreRuntime r;
            r.uiEnabled_.store(true);
            Register(r, decoder, 48000, 24, 12, 0x716c6163); // QLAC
            r.OnAudioUnitInitialized(child, nullptr, 48000, 2, 16, 7, true);
            Check(r.BoundConverter() == decoder && r.graphSourceBits_ == 24,
                  "old 16-bit evidence cannot lower current QLAC precision");
        }
        for (auto format : {0x616c6163u, kAppleLinearPcm, 0x71616163u}) {
            AudioCoreRuntime r;
            r.uiEnabled_.store(true);
            Register(r, decoder, 48000, 24, 12);
            Register(r, other, 48000, 24, 14, format);
            r.OnAudioUnitInitialized(child, nullptr, 48000, 2, 24, 7, true);
            Check(!r.BoundConverter(), "multiple live sources prevent a rate-only guess");
            r.OnAudioUnitInitialized(child, nullptr, 48000, 2, 16, 12, true);
            Check(r.BoundConverter() == decoder && r.graphSourceBits_ == 24,
                  "an exact live observation wins even when other sources match");
        }
        {
            AudioCoreRuntime r;
            Register(r, decoder, 48000); Bind(r, decoder, 48000);
            r.OnAudioUnitStarted(child);
            Register(r, other, 48000, 16, 12);
            r.OnAudioUnitInitialized(parent, other, 48000, 2, 16, 12);
            Pcm(r, other, 48000);
            r.OnAudioUnitInitialized(parent, nullptr, 48000, 2, 24, 7, true);
            Check(r.BoundConverter() == decoder && r.pendingGraphBind_.converter == other,
                  "ambiguous prefetch hint preserves both known decoder identities");
            Drain(r, decoder);
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.BoundConverter() == other && r.coordinator_.BufferedFrames() == 2,
                  "ambiguous prefetch hint preserves the successor's PCM");
        }
    }
    static void SameRateHandoffWithLivePredecessor() {
        const auto old = reinterpret_cast<void*>(0x4100);
        const auto next = reinterpret_cast<void*>(0x4200);
        const auto parent = reinterpret_cast<void*>(0x4300);
        const auto client = reinterpret_cast<void*>(0x4400);
        const auto otherChild = reinterpret_cast<void*>(0x4500);
        enum class Case { Reuse, DifferentChild, WrongDepth, Paused };
        for (auto test : {Case::Reuse, Case::DifferentChild, Case::WrongDepth, Case::Paused}) {
            CaptureEndpoint output;
            AudioCoreRuntime r;
            auto& c = r.coordinator_;
            Register(r, old, 48000); Bind(r, old, 48000);
            const auto child = r.graphUnit_;
            r.OnAudioUnitStarted(parent);
            r.OnNativeClientStarted(client, S_OK);
            Pcm(r, old, 48000);
            Check(c.gate_.MarkPrebuffered(c.token_) && c.outputGate_.CommitCutover(c.token_),
                  "24-bit predecessor is active");
            Check(r.OnStreamingProducerEndOfStream(old), "predecessor reached streaming EOF");
            r.OnNativeClientStopped(client, S_OK);
            r.OnAudioUnitStopped(parent);
            r.OnAudioUnitUninitialized(child);
            Check(r.endOfStreamDrainPending_ && r.IsConverterBound(old),
                  "old decoder remains bound during the sealed drain");
            if (test == Case::Paused) r.OnTransportPlaybackState(1, false, 42);
            Register(r, next, 48000, test == Case::WrongDepth ? 24 : 16, 12);
            r.OnAudioUnitInitialized(test == Case::DifferentChild ? otherChild : child,
                                     nullptr, 48000, 2, 16, 7, true);
            if (test != Case::Reuse) {
                Check(r.BoundConverter() == old && !r.pendingGraphBind_.converter,
                      "drain exception requires the same child, matching depth and no pause");
                continue;
            }
            Check(r.BoundConverter() == old && r.pendingGraphBind_.converter == next,
                  "only the draining registration is excluded from the successor search");
            Pcm(r, next, 48000);
            r.OnAudioUnitStarted(parent);
            r.OnNativeClientStarted(client, S_OK);
            r.endOfStreamDrainRemainingMs_ = 0;
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.BoundConverter() == next && r.graphStarted_ && r.graphObservationId_ == 12,
                  "16-bit successor and parent-only Start survive the 24-bit drain");
            VerifyFirstSamples(r, output, 48000, 16);
        }
    }
    static void SeekWithTransientDecoders() {
        const auto old = reinterpret_cast<void*>(0x4100);
        const auto next = reinterpret_cast<void*>(0x4200);
        const auto parent = reinterpret_cast<void*>(0x4300);
        const auto client = reinterpret_cast<void*>(0x4400);
        const auto other = reinterpret_cast<void*>(0x4500);
        enum class Case { Reuse, OldCookie, OldRegistration, DifferentUnit, Ambiguous, FailedTeardown, Skip };
        for (auto test : {Case::Reuse, Case::OldCookie, Case::OldRegistration, Case::DifferentUnit,
                          Case::Ambiguous, Case::FailedTeardown, Case::Skip}) {
            CaptureEndpoint output;
            AudioCoreRuntime r;
            Register(r, old, 48000); Bind(r, old, 48000);
            const auto child = r.graphUnit_;
            r.OnAudioUnitStarted(parent);
            r.OnTransportSeekBegin(13);
            if (test == Case::OldRegistration) Register(r, next, 48000, 24, 3);
            r.OnAudioUnitUninitialized(child, test == Case::FailedTeardown ? 0 : 4);
            if (test == Case::Skip) r.OnTransportSkip();
            if (test == Case::OldRegistration) {
                ConverterRegistrationSnapshot snapshot{};
                Check(r.registry_.Snapshot(next, snapshot), "transient registration exists");
                snapshot.registration.observationId = 12;
                Check(r.registry_.Register(snapshot.registration, true), "refresh without a new lifetime");
            } else {
                Register(r, next, 48000, 24, 12);
            }
            if (test == Case::Ambiguous) Register(r, other, 48000, 24, 14);
            r.OnAudioUnitInitialized(test == Case::DifferentUnit ? other : child,
                                     nullptr, 48000, 2, 24, test == Case::OldCookie ? 4 : 7, true);
            if (test != Case::Reuse) {
                Check(!r.BoundConverter(), "seek must prove a unique new registration on the same unit");
                continue;
            }
            r.OnAudioUnitStarted(parent);
            r.OnNativeClientStarted(client, S_OK);
            Check(r.BoundConverter() == next && r.seekFence_ && !r.seekFenceReleaseTick_,
                  "only the new decoder captures while the scrubber is held");
            r.OnTransportSeekCommit(13);
            Check(r.BoundConverter() == next && r.graphObservationId_ == 12 &&
                  r.seekFence_ && r.seekFenceReleaseTick_, "seek commit retains the new decoder");
            Pcm(r, next, 48000);
            r.seekFenceReleaseTick_ = 1; // deterministically expire the quiet period
            VerifyFirstSamples(r, output, 48000, 24);
        }
    }
    static void NaturalHandoffAfterTeardown() {
        // 96 kHz -> 48 kHz, as observed on Apple Music 1.7. The old child is
        // uninitialized and reused; only the hardware parent gets Start.
        for (const bool producerBusy : {false, true}) {
            for (const bool reuseParent : {false, true}) {
                CaptureEndpoint output;
                AudioCoreRuntime r;
                auto& c = r.coordinator_;
                const auto old = reinterpret_cast<void*>(0x4100);
                const auto next = reinterpret_cast<void*>(0x4200);
                const auto parent = reinterpret_cast<void*>(0x4300);
                const auto nextParent = reuseParent ? parent : reinterpret_cast<void*>(0x4600);
                const auto oldClient = reinterpret_cast<void*>(0x4400);
                const auto nextClient = reinterpret_cast<void*>(0x4500);
                const std::wstring savedEndpoint = L"saved WASAPI endpoint";
                r.SetOutputDevice(savedEndpoint);
                Register(r, old); Bind(r, old);
                const auto child = r.graphUnit_;
                r.OnAudioUnitStarted(parent);
                r.OnNativeClientStarted(oldClient, S_OK);
                Pcm(r, old, 96000);
                Check(c.gate_.MarkPrebuffered(c.token_) && c.outputGate_.CommitCutover(c.token_),
                      "fixture has an active old track");
                Register(r, next, 48000);
                Check(r.OnStreamingProducerEndOfStream(old), "old source reached EOF");
                r.OnNativeClientStopped(oldClient, S_OK);
                r.OnAudioUnitStopped(parent);
                r.OnAudioUnitUninitialized(child);
                r.OnConverterDisposed(old);
                r.OnAudioUnitInitialized(child, next, 48000, 2, 24, 1);
                Pcm(r, next, 48000);
                bool leaseAvailable = !producerBusy;
                r.callbacks_.context = &leaseAvailable;
                r.callbacks_.tryAcquireProducer = [](void* ctx) noexcept { return *static_cast<bool*>(ctx); };
                if (producerBusy) {
                    r.endOfStreamDrainRemainingMs_ = 0;
                    r.FinalizeEndOfStreamDrainLocked();
                    Check(!r.graphBound_ && r.pendingGraphBind_.converter == next,
                          "pending child waits for the producer lease after drain");
                }
                if (!reuseParent) r.OnNativeClientStarted(nextClient, S_OK);
                r.OnAudioUnitStarted(nextParent);
                if (reuseParent) r.OnNativeClientStarted(nextClient, S_OK);
                else r.OnAudioUnitStarted(parent); // a second, unrelated Start cannot steal this parent
                if (!producerBusy) {
                    Check(r.BoundConverter() == old, "parent Start preserves the old draining tail");
                    r.endOfStreamDrainRemainingMs_ = 0;
                    r.FinalizeEndOfStreamDrainLocked();
                } else {
                    leaseAvailable = true;
                    r.TryBindPendingGraphLocked();
                }
                Check(r.BoundConverter() == next && r.graphStarted_ && r.graphOutputUnit_ == nextParent,
                      "parent-only Start survives old child teardown and drain");
                VerifyFirstSamples(r, output, 48000, 24);
                Check(output.endpoint == savedEndpoint, "first open uses the saved WASAPI endpoint");
            }
        }
    }
    static void PredecodeCases() {
        const auto decoder = reinterpret_cast<void*>(0x1000);
        const auto successor = reinterpret_cast<void*>(0x3000);
        const auto nextUnit = reinterpret_cast<void*>(0x4000);
        const auto prepare = [&](AudioCoreRuntime& r) {
            Register(r, decoder); Bind(r, decoder);
            r.OnAudioUnitStarted(r.graphUnit_);
            Register(r, successor, 48000);
            r.OnAudioUnitInitialized(nextUnit, successor, 48000, 2, 24, 1);
        };
        {
            AudioCoreRuntime r;
            prepare(r);
            Pcm(r, decoder, 96000);
            unsigned staged = 0;
            while (!r.ShouldDeferPcmPull(successor, 2) && staged < 300) {
                Pcm(r, successor, 48000);
                ++staged;
            }
            Check(staged > 0 && staged < 300, "next-song predecode has bounded backpressure");
            Check(r.coordinator_.BufferedFrames() == 2, "next-song PCM never enters current queue");
            Pcm(r, decoder, 96000);
            Check(r.coordinator_.BufferedFrames() == 4, "full prefetch leaves current decoder runnable");
            r.OnAudioUnitInitialized(r.graphUnit_, decoder, 96000, 2, 24, 1);
            r.OnAudioUnitStarted(nextUnit);
            Drain(r, decoder);
            r.OnAudioUnitUninitialized(r.graphUnit_);
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.BoundConverter() == successor && r.coordinator_.BufferedFrames() == staged * 2,
                  "old-unit teardown retains all staged successor PCM across EOF");
        }
        for (bool disposeDecoder : {false, true}) {
            AudioCoreRuntime r;
            prepare(r);
            if (disposeDecoder) r.OnConverterDisposed(successor);
            else {
                r.OnAudioUnitStopped(nextUnit);
                Check(r.graphStarted_ && r.BoundConverter() == decoder,
                      "stopping prefetch cannot stop the current song");
                r.OnAudioUnitUninitialized(nextUnit);
                r.registry_.Retire(successor);
            }
            Register(r, successor, 48000); // reused address, unrelated registration
            Drain(r, decoder);
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.BoundConverter() != successor && !r.pendingCaptureOwner_,
                  "canceled or disposed prefetch cannot revive through pointer reuse");
        }
        {
            AudioCoreRuntime r;
            Register(r, decoder); Bind(r, decoder);
            const auto parent = reinterpret_cast<void*>(0x7000);
            const auto nextParent = reinterpret_cast<void*>(0x8000);
            r.OnAudioUnitStarted(parent);
            Register(r, successor, 48000);
            r.OnAudioUnitInitialized(nextUnit, successor, 48000, 2, 24, 1);
            r.OnAudioUnitStarted(nextParent);
            Check(r.BoundConverter() == decoder && r.graphOutputUnit_ == parent,
                  "prefetched parent Start preserves the current output identity");
            Drain(r, decoder);
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.BoundConverter() == successor && r.graphOutputUnit_ == nextParent &&
                  r.graphStarted_, "parent-only Start is retained across natural handoff");
            r.OnAudioUnitStopped(parent);
            Check(r.graphStarted_ && r.BoundConverter() == successor,
                  "late old-parent Stop cannot stop the new parent");
        }
        {
            AudioCoreRuntime r;
            Register(r, decoder); Bind(r, decoder);
            const auto unit = r.graphUnit_;
            r.OnAudioUnitStarted(unit);
            Register(r, successor, 48000);
            r.OnAudioUnitInitialized(unit, successor, 48000, 2, 24, 1);
            r.OnAudioUnitStarted(unit);
            Check(r.BoundConverter() == decoder, "reused AudioUnit also defers a distinct decoder");
            Drain(r, decoder);
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.BoundConverter() == successor && r.graphStarted_,
                  "reused AudioUnit promotes its next decoder after EOF");
        }
        for (bool confirmBeforeStart : {false, true}) {
            AudioCoreRuntime r;
            prepare(r);
            r.OnTransportSkipArm(10);
            if (confirmBeforeStart) {
                r.OnTransportSkip(10);
                r.TryBindPendingGraphLocked();
                Check(!r.graphBound_, "Next alone cannot choose an unconfirmed prefetched target");
                const auto oldParent = r.graphOutputUnit_;
                r.OnAudioUnitStarted(reinterpret_cast<void*>(0x9990));
                Check(!r.graphBound_ && r.pendingGraphBind_.awaitingSelectionStart &&
                      r.graphOutputUnit_ == oldParent,
                      "an unrelated parent cannot confirm a manual selection or replace its old output");
            }
            r.OnAudioUnitStarted(nextUnit);
            if (!confirmBeforeStart) r.OnTransportSkip(10);
            Check(r.BoundConverter() == successor && r.graphStarted_,
                  "Next promotes exact prepared target in either IPC/native ordering");
        }
        {
            AudioCoreRuntime r;
            prepare(r);
            Pcm(r, successor, 48000);
            bool producerAvailable = false;
            r.callbacks_.context = &producerAvailable;
            r.callbacks_.tryAcquireProducer = [](void* context) noexcept {
                return *static_cast<bool*>(context);
            };
            r.nativeStarted_ = true;
            r.OnTransportSelectionArm(60);
            r.OnTransportSkip(60);
            r.OnAudioUnitInitialized(nextUnit, successor, 48000, 2, 24, 1);
            r.TryBindPendingGraphLocked();
            Check(!r.graphBound_, "manual prepared-target handoff waits for producer lease");
            producerAvailable = true;
            r.TryBindPendingGraphLocked();
            Check(r.BoundConverter() == successor && r.coordinator_.BufferedFrames() == 2,
                  "worker retries manual prepared-target bind after producer releases");
        }
        {
            AudioCoreRuntime r;
            prepare(r);
            Register(r, successor, 48000); // missed Dispose must still fail the lifetime check
            Drain(r, decoder);
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.BoundConverter() != successor && !r.pendingCaptureOwner_,
                  "changed registration identity invalidates a pending handoff");
        }
        {
            AudioCoreRuntime r;
            Register(r, decoder); Bind(r, decoder);
            r.OnAudioUnitStarted(r.graphUnit_);
            Register(r, successor, 48000);
            ConverterRegistrationSnapshot snapshot{};
            Check(r.registry_.Snapshot(successor, snapshot), "pending precision registration");
            snapshot.registration.sourceBitDepth = 0;
            Check(r.registry_.Register(snapshot.registration), "register before source cookie");
            r.OnAudioUnitInitialized(nextUnit, successor, 48000, 2, 24, 1);
            r.OnAudioUnitStarted(nextUnit);
            Drain(r, decoder);
            r.FinalizeEndOfStreamDrainLocked();
            Check(!r.graphBound_ && r.pendingGraphBind_.converter == successor,
                  "missing source precision keeps the observed successor pending");
            r.OnConverterSourcePrecision(successor, 24, 48000, 2);
            r.TryBindPendingGraphLocked();
            Check(r.BoundConverter() == successor, "late source cookie completes the deferred bind");
        }
        {
            AudioCoreRuntime r;
            prepare(r);
            r.nativeStarted_ = true;
            r.OnAudioUnitStarted(nextUnit); // eager Start predates the user selection
            r.OnTransportSelectionArm(20);
            r.OnTransportSkip(20);
            r.OnAudioUnitStarted(reinterpret_cast<void*>(0x9000));
            Check(r.BoundConverter() == decoder,
                  "unknown parent Start cannot confirm a manually selected prefetch");
            r.OnAudioUnitStopped(r.graphUnit_);
            r.TryBindPendingGraphLocked();
            Check(!r.graphBound_, "row selection cannot play a different prefetched song");
            const auto selected = reinterpret_cast<void*>(0x5000);
            const auto selectedUnit = reinterpret_cast<void*>(0x6000);
            Register(r, selected, 44100);
            r.OnAudioUnitInitialized(selectedUnit, selected, 44100, 2, 24, 1);
            r.OnAudioUnitStarted(selectedUnit);
            Check(r.BoundConverter() == selected && !r.pendingCaptureOwner_,
                  "manual selection replaces unchosen prefetch immediately");
        }
        {
            AudioCoreRuntime r;
            prepare(r);
            r.OnTransportPlaybackState(30, false, 1);
            r.OnAudioUnitStarted(nextUnit);
            Drain(r, decoder);
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.BoundConverter() == decoder && r.userPauseIntent_,
                  "prefetched Start cannot revoke an explicit pause");
            r.OnTransportPlaybackState(31, true, 1);
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.BoundConverter() == successor, "resume permits the pending natural handoff");
        }
        {
            AudioCoreRuntime r;
            prepare(r);
            r.OnTransportPlaybackState(40, false, 1);
            r.OnTransportSelectionArm(41);
            r.OnTransportSkip(41);
            r.OnTransportPlaybackState(42, false, 2);
            r.OnAudioUnitInitialized(nextUnit, successor, 48000, 2, 24, 1);
            r.OnAudioUnitStarted(nextUnit);
            Check(r.BoundConverter() == successor && r.userPauseIntent_,
                  "paused selection binds target while respecting authoritative pause");
            r.OnTransportPlaybackState(43, true, 2);
            Check(!r.userPauseIntent_ && r.BoundConverter() == successor,
                  "confirmed playback of selected song clears the old pause");
        }
        {
            AudioCoreRuntime r;
            prepare(r);
            r.OnTransportSeekBegin(50);
            Check(!r.pendingGraphBind_.converter && !r.pendingCaptureOwner_,
                  "seek cancels prefetched identity and PCM from the old timeline");
        }
    }
    static void ManualAndDisposeCases() {
        const auto decoder = reinterpret_cast<void*>(0x1010);
        const auto future = reinterpret_cast<void*>(0x4050);
        const auto start = [&](AudioCoreRuntime& r) {
            Register(r, decoder); Bind(r, decoder);
            r.OnAudioUnitStarted(r.graphUnit_);
            r.nativeStarted_ = true;
            Pcm(r, decoder, 96000);
            auto& c = r.coordinator_;
            Check(c.gate_.MarkPrebuffered(c.token_) && c.outputGate_.CommitCutover(c.token_),
                  "fixture commits gate with captured stereo PCM");
            r.OnTransportPlaybackState(5, true, 100);
        };
        {
            AudioCoreRuntime r; start(r);
            r.OnTransportSelectionArm(6);
            Register(r, future, 48000);
            const auto nextUnit = reinterpret_cast<void*>(0x9010);
            r.OnAudioUnitInitialized(nextUnit, future, 48000, 2, 24, 1);
            r.OnAudioUnitStarted(nextUnit);
            r.OnConverterDisposed(future);
            Check(r.BoundConverter() == decoder && !r.endOfStreamDrainPending_,
                  "row highlight and canceled prefetch leave the playing item intact");
            r.OnAudioUnitStopped(r.graphUnit_);
            Check(r.streamingProducerDrainPending_, "owning stop awaits final producer callback");
            r.OnConverterDisposed(decoder);
            Check(r.endOfStreamDrainPending_ && r.endOfStreamDrainRegistration_ &&
                  !r.streamingProducerDrainPending_, "early dispose seals the real stream before unregistering");
            auto& src = *r.coordinator_.source_;
            std::int32_t samples[8]{}; std::uint32_t n{}; bool eof{};
            Check(src.Prepare(4) == S_OK && src.Fill(samples, 4, n, eof) == S_OK && n == 2 && eof &&
                  samples[0] == 0x20000000 && samples[1] == -0x20000000 &&
                  samples[2] == 0x40000000 && samples[3] == -0x40000000,
                  "both original stereo frames survive early decoder disposal");
            Register(r, decoder);
            r.endOfStreamDrainRemainingMs_ = 0;
            r.FinalizeEndOfStreamDrainLocked();
            Check(!r.graphBound_, "early dispose cannot revive a new decoder at the same address");
        }
        {
            AudioCoreRuntime r; start(r);
            r.OnAudioUnitStopped(r.graphUnit_);
            r.OnTransportPlaybackState(6, false, 100);
            r.OnConverterDisposed(decoder);
            r.endOfStreamDrainRemainingMs_ = 0;
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.endOfStreamDrainPending_ && r.coordinator_.PendingSourceFrames() == 2,
                  "pause between scheduler Stop and Dispose retains the sealed tail");
        }
        {
            AudioCoreRuntime r; start(r);
            r.OnStreamingProducerEndOfStream(decoder);
            r.OnConverterDisposed(decoder);
            r.OnAudioUnitStopped(r.graphUnit_);
            Check(r.endOfStreamDrainPending_ && r.coordinator_.PendingSourceFrames() == 2,
                  "a final zero-packet Fill plus Dispose also seals before a late scheduler Stop");
        }
        for (bool itemFirst : {false, true}) {
            AudioCoreRuntime r; start(r);
            r.OnTransportSelectionArm(6);
            if (itemFirst) r.OnTransportPlaybackState(7, true, 200);
            r.OnAudioUnitStopped(r.graphUnit_);
            if (!itemFirst) r.OnTransportPlaybackState(7, true, 200);
            Check(!r.graphBound_ && !r.endOfStreamDrainPending_, "single click plus item/Stop in either order skips old media");
        }
        {
            AudioCoreRuntime r; start(r);
            r.OnTransportSelectionArm(6);
            r.directSelectionArmDeadlineTick_.store(GetTickCount64() - 1);
            r.OnTransportPlaybackState(7, true, 200);
            r.OnAudioUnitStopped(r.graphUnit_);
            Check(r.streamingProducerDrainPending_, "expired click cannot discard a later natural tail");
        }
        {
            AudioCoreRuntime r; start(r);
            r.OnTransportPlaybackState(6, false, 100);
            r.OnTransportSelectionArm(7);
            Check(r.userPauseIntent_, "highlight alone never revokes the player's explicit pause");
        }
        {
            AudioCoreRuntime r; start(r);
            auto& c = r.coordinator_;
            auto format = c.SourceFormat();
            format.validBits = format.containerBits = 16;
            format.sourceValidBits = 24;
            ResampledPcmSource converted;
            Check(converted.Configure(*c.source_, c.SourceFormat(), format, 4) == S_OK,
                  "configure depth conversion");
            Check(converted.Prepare(4) == kAudioSourceWouldBlock && converted.PendingSourceFrames() == 2,
                  "partial source is staged before changing buffer size");
            Check(converted.ReserveOutputFrames(16) == S_OK, "grow buffer without resetting the converter");
            c.SealEndOfStream();
            std::int32_t data[32]{}; std::uint32_t n{}; bool eof{};
            Check(converted.Prepare(16) == S_OK && converted.Fill(data, 16, n, eof) == S_OK &&
                  n == 2 && eof && data[0] > 0 && data[1] < 0, "new period retains staged stereo tail");
        }
        Check(ammod::ui::IsRowPlayButton(L"PlayTrackButton", L"", L"") &&
              ammod::ui::IsRowPlayButton(L"", L"", L"播放") &&
              !ammod::ui::IsRowPlayButton(L"MoreButton", L"", L"More") &&
              !ammod::ui::IsRowPlayButton(L"Heart", L"", L"Add to Playlist"), "only play controls confirm a row click");
    }

    static void PauseReleaseFailure() {
        for (bool legacy : {false, true}) {
            CaptureEndpoint output;
            struct Observed { HRESULT result{}; unsigned releases{}; } observed;
            AudioCoreRuntime r;
            auto& c = r.coordinator_;
            const auto decoder = reinterpret_cast<void*>(0x1000);
            Register(r, decoder, 44100);
            Bind(r, decoder, 44100);
            c.sink_.store(&output);
            Pcm(r, decoder, 44100);
            Pcm(r, decoder, 44100);
            Check(c.OpenEndpoint() == S_OK && c.Start() == S_OK, "open test output before pause");
            const auto queued = c.PendingSourceFrames();
            output.drainResult = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            r.callbacks_.context = &observed;
            r.callbacks_.onEvent = [](void* context, AudioCoreRuntimeEvent event, HRESULT hr) noexcept {
                if (event != AudioCoreRuntimeEvent::EndpointReleased) return;
                auto& out = *static_cast<Observed*>(context);
                ++out.releases; out.result = hr;
            };
            if (legacy) r.OnTransportPlayPause(1);
            else r.OnTransportPlaybackState(1, false, 42);
            r.FlushPendingEvents(); // no runtime worker in this fixture
            Check(observed.releases == 1 && observed.result == output.drainResult,
                  "pause must not publish release success after a drain error");
            r.OnTransportPlaybackState(2, false, 42);
            r.FlushPendingEvents();
            Check(observed.releases == 1 && c.EndpointReleased() && r.UiEnabled() &&
                  queued == 2 && c.PendingSourceFrames() == queued, "repeated pause keeps error and PCM");
            c.sink_.store(&output); // pause reselects the configured backend
            Check(c.ResumeEndpoint() == S_OK && !c.EndpointReleased() &&
                  c.PendingSourceFrames() == 0 && output.stereo[0] == 0x20000000,
                  "resume retained PCM after a failed drain without a new producer block");
        }
    }

    static void AudioQueueHandoff() {
        const auto aq = reinterpret_cast<void*>(0x8b00);
        const auto other = reinterpret_cast<void*>(0x8a00);
        const auto decoder = reinterpret_cast<void*>(0x8300);
        const auto stale = reinterpret_cast<void*>(0x8400);
        const auto parent = reinterpret_cast<void*>(0x8500);
        const auto child = reinterpret_cast<void*>(0x8600);
        {
            AudioCoreRuntime r;
            r.SetOutputDevice(L"asio:{00000000-0000-0000-0000-000000000001}");
            r.SetUiEnabled(true);
            Check(!r.ClockSync().Enabled(), "ASIO does not receive WASAPI queue timestamps");
            r.SetOutputDevice(L"");
            Check(r.ClockSync().Enabled(), "WASAPI queue timing follows selected output");
            r.SetUiEnabled(false);
            Check(!r.ClockSync().Enabled(), "shared mode leaves AudioQueue clocks alone");
        }
        {
            AudioCoreRuntime r;
            r.SetUiEnabled(true);
            r.OnAudioQueueCreated(aq, 48000, 0x616c6163, 4);
            r.OnAudioQueueStarting(aq, 1);
            {
                AudioQueueLedger::ScopedAqContext scoped(aq);
                r.OnAudioUnitInitialized(child, nullptr, 48000, 2, 0);
                r.OnAudioUnitStarted(parent);
                Register(r, decoder, 48000);
                r.BindConverterToCurrentAq(decoder);
            }
            r.OnAudioQueueStarted(aq, 2);
            Check(r.graphStarted_ && r.graphOutputUnit_ == parent && r.BoundConverter() == decoder,
                  "owning AudioQueue retains parent Start across delayed binding");
            r.OnAudioQueueEnqueue(aq, 1, 0, 1, 1);
            const float samples[]{0, 0, .25f, -.25f, .5f, -.5f, 0, 0};
            const ApplePcmFormatView format{kAppleLinearPcm, kAppleFormatFlagIsFloat, 8, 1, 8, 2, 32, 48000};
            const ApplePcmBufferView buffer{2, sizeof(samples), samples};
            Check(r.OnPcmOutput(decoder, format, {1, &buffer}, 4) && r.coordinator_.PendingSourceFrames() == 2,
                  "leading and trailing trim occurs before frame accounting");
            r.OnTransportPlaybackState(1, false, 17);
            r.OnAudioQueuePaused(aq, 3, 10'000'000);
            r.OnAudioQueueStarting(aq, 4);
            r.OnAudioQueueStarted(aq, 5);
            Check(r.userPauseIntent_ && r.coordinator_.PendingSourceFrames() == 2,
                  "a temporary AQ start does not override a confirmed pause");
        }
        {
            AudioCoreRuntime r;
            r.SetUiEnabled(true);
            r.OnAudioQueueCreated(other, 48000, 0x616c6163, 1);
            r.OnAudioQueueCreated(aq, 48000, 0x616c6163, 1);
            Register(r, decoder, 48000, 24, 2);
            Register(r, stale, 48000, 24, 3);
            r.QueueLedger().BindConverterToAq(other, stale);
            r.QueueLedger().BindConverterToAq(aq, decoder);
            r.OnAudioQueueStarting(aq, 10);
            r.OnAudioUnitInitialized(child, nullptr, 48000, 2, 24);
            Check(r.BoundConverter() == decoder, "starting queue outranks a newer orphan observation");
            r.OnAudioQueueStarted(aq, 12);
            r.OnAudioUnitInitialized(child, stale, 48000, 2, 24, 3);
            Check(r.BoundConverter() == decoder, "older queue cannot steal a newer live graph");
            r.OnTransportSeekBegin(7);
            r.OnTransportSeekCommit(7);
            Check(r.seekFence_, "committed seek awaits fresh queue");
            const auto stray = reinterpret_cast<void*>(0x8c00);
            r.OnAudioQueueCreated(stray, 96000, 0x616c6163, 1);
            r.OnAudioQueueStarting(stray, 16);
            r.OnAudioQueueStarted(stray, 18);
            Check(r.seekFence_, "unrelated prefetch cannot end the seek quiet period");
            r.OnAudioQueueStarting(aq, 20);
            r.OnAudioQueueStarted(aq, 21);
            Check(!r.seekFence_ && r.BoundConverter() == decoder, "bound queue ends committed seek immediately");
        }
    }

    static void Run() {
        AudioQueueHandoff();
        PauseReleaseFailure();
        FirstPlayWithLateDecoder();
        CrossThreadPrecision();
        SameRateHandoffWithLivePredecessor();
        SeekWithTransientDecoders();
        NaturalHandoffAfterTeardown();
        ManualAndDisposeCases();
        PredecodeCases();
        const auto decoder = reinterpret_cast<void*>(0x1000);
        {
            AudioCoreRuntime r;
            Register(r, decoder); Bind(r, decoder);
            const auto currentUnit = r.graphUnit_;
            r.OnAudioUnitStarted(currentUnit);
            const auto generation = r.boundMediaGeneration_.load();
            const auto successor = reinterpret_cast<void*>(0x3000);
            const auto nextUnit = reinterpret_cast<void*>(0x4000);
            Register(r, successor, 48000);
            r.OnAudioUnitInitialized(nextUnit, successor, 48000, 2, 24, 1);
            Check(r.BoundConverter() == decoder && r.boundMediaGeneration_.load() == generation,
                  "predecoded AudioUnit init cannot retire the playing decoder");
            Check(r.graphUnit_ == currentUnit && r.graphRate_ == 96000,
                  "prefetch preserves current graph identity and sample rate");
            r.OnAudioUnitStarted(nextUnit);
            Check(r.BoundConverter() == decoder && r.graphOutputUnit_ != nextUnit,
                  "prefetched Start cannot become the current output parent");
            Drain(r, decoder);
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.BoundConverter() == successor && r.graphUnit_ == nextUnit &&
                  r.graphRate_ == 48000 && r.graphStarted_,
                  "natural EOF promotes the started format-changing successor");
            r.OnAudioUnitStopped(currentUnit);
            r.OnAudioUnitUninitialized(currentUnit);
            Check(r.BoundConverter() == successor && r.graphStarted_,
                  "late old-unit lifecycle cannot retire the promoted successor");
        }
        {
            AudioCoreRuntime r;
            Register(r, decoder); Bind(r, decoder);
            const auto generation = r.boundMediaGeneration_.load();
            Drain(r, decoder);
            r.endOfStreamDrainRemainingMs_ = 3000;
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.endOfStreamDrainPending_, "unexpired drain preserves tail");
            r.endOfStreamDrainRemainingMs_ = 0;
            r.userPauseIntent_ = true;
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.endOfStreamDrainPending_, "long user pause never expires tail");
            r.OnTransportSelectionArm(1);
            Check(!r.userPauseIntent_ && r.selectionAwaitingStart_, "selection clears stale pause but awaits play");
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.endOfStreamDrainPending_, "highlight alone cannot finalize/restart audio");
            r.selectionAwaitingStart_ = false;
            r.FinalizeEndOfStreamDrainLocked();
            Check(!r.endOfStreamDrainPending_ && r.graphBound_ &&
                  r.boundMediaGeneration_.load() > generation, "stalled EOF rearms reused live decoder");
            Check(r.coordinator_.Phase() == AudioCoreGatePhase::Capturing,
                  "rearmed decoder waits for real PCM, never opens device at stop");
        }
        {
            AudioCoreRuntime r;
            Register(r, decoder); Bind(r, decoder); Drain(r, decoder);
            r.registry_.Retire(decoder);
            Register(r, decoder); // same address, new registration
            r.FinalizeEndOfStreamDrainLocked();
            Check(!r.graphBound_, "retired/reused pointer cannot revive an unrelated decoder");
        }
        {
            AudioCoreRuntime r;
            Register(r, decoder); Bind(r, decoder); Drain(r, decoder);
            const auto successor = reinterpret_cast<void*>(0x3000);
            Register(r, successor, 48000);
            r.graphConverter_ = successor; r.graphRate_ = 48000;
            r.TryBindGraphLocked();
            r.FinalizeEndOfStreamDrainLocked();
            Check(r.graphBound_ && r.BoundConverter() == successor && r.graphRate_ == 48000,
                  "format-changing successor wins over same-converter EOF fallback");
        }
        {
            AudioCoreRuntime r;
            r.uiEnabled_.store(true); r.userPauseIntent_ = true;
            r.resumeProducerPending_ = r.resumePrebufferPending_ = true;
            r.OnTransportSelectionArm(7);
            Check(!r.resumeProducerPending_ && !r.resumePrebufferPending_, "selection clears old resume work");
            r.OnTransportPlaybackState(8, false, 42);
            Check(r.userPauseIntent_, "new explicit pause overrides selection");
            r.OnTransportPlaybackState(9, true, 43);
            Check(!r.userPauseIntent_ && !r.selectionAwaitingStart_, "confirmed new play removes pause fence");
            r.userPauseIntent_ = true;
            r.nativeStartedAfterUserPause_ = r.nativeStarted_ = r.graphStarted_ = true;
            r.OnTransportSelectionArm(10);
            Check(!r.selectionAwaitingStart_, "native Start before selection IPC must not leave a stale fence");
        }
    }
};
}

struct FakeTransport {
    ammod::media::Identity original{L"Same title", L"Artist A", L"Album", 1, 100};
    ammod::media::Identity neighbor{L"Same title", L"Artist B", L"Album", 2, 100};
    bool playing{true}, changed{}, previousAvailable{true}, singleton{}, wrongReturn{};
    int steps{}, seeks{};
    auto Read() { return changed ? neighbor : original; }
    bool Playing() { return playing; }
    bool SeekStart() { ++seeks; return true; }
    bool Step(bool previous) {
        ++steps;
        if (!changed && previous && !previousAvailable) return false;
        if (!singleton && !(changed && wrongReturn)) changed = !changed;
        return true;
    }
    void Pause() { playing = false; }
    void Wait() {}
};

int main() {
    ammod::audio_v2::AudioCoreRuntimeRegression::Run();
    FakeTransport t;
    Check(ammod::media::Reopen(t, t.original) && t.steps == 2 && !t.changed,
          "reopen verifies artist/album as well as title");
    t = {}; t.playing = false;
    Check(!ammod::media::Reopen(t, t.original) && t.steps == 0 && t.seeks == 0,
          "paused setting change issues no playback commands");
    t = {}; t.previousAvailable = false;
    Check(ammod::media::Reopen(t, t.original) && !t.changed, "first-item fallback returns via next/previous");
    t = {}; t.singleton = true;
    Check(!ammod::media::Reopen(t, t.original) && t.steps == 2,
          "single-item queue terminates without unconfirmed compensating skips");
    t = {}; t.wrongReturn = true;
    Check(!ammod::media::Reopen(t, t.original), "failed return cannot report success");
    std::puts("Playback lifecycle and settings restart regressions passed (no audio device acquired)");
}
