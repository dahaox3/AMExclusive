// Exercise the production callbacks without an Apple process, Apple libraries,
// a native filter or a running hook. Only the CF token and rate accessors are fake.
#include "../src/LosslessQualityLock.cpp"
#include <cstdlib>
#include <thread>

namespace {
using namespace ammod::quality;
struct Alternate { bool lossless; double rate; };

void Check(bool ok, const char* label) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", label);
        std::exit(1);
    }
}

unsigned char __cdecl Allowed(void* alt, void*, void*) {
    return static_cast<Alternate*>(alt)->lossless;
}

struct Fixture {
    LeafState leaf;
    LeafState* leafHandle{&leaf};
    WrapperState wrapper;
    WrapperState* wrapperHandle{&wrapper};
    explicit Fixture(std::uint16_t tier)
        : leaf(&Allowed, nullptr, nullptr, tier),
          wrapper(std::vector<LeafBinding>{{&leaf, nullptr}}) {}

    void Evaluate(std::initializer_list<Alternate> candidates, double expected, bool disabled = false) {
        WrapperPreReset(&wrapperHandle);
        for (auto alt : candidates) WrapperPreObserve(&alt, &wrapperHandle, nullptr);
        LeafReset(&leafHandle);
        for (auto alt : candidates) LeafObserve(&alt, &leafHandle, nullptr);
        for (auto alt : candidates) {
            const bool keep = disabled || (alt.rate == expected && alt.lossless);
            Check((LeafAccept(&alt, &leafHandle, nullptr) != 0) == keep, "leaf rate selection");
            Check((WrapperPostAccept(&alt, &wrapperHandle, nullptr) != 0) == keep, "post filter");
        }
    }
};
} // namespace

int main() {
    using namespace ammod::quality;
    arrayValue = [](const void* token, std::int64_t) { return token; };
    dataBytes = [](const void* token) { return static_cast<const unsigned char*>(token); };
    maxSampleRate = [](void* alt) { return static_cast<Alternate*>(alt)->rate; };
    Check(MaximumSourceSampleRate() == 96000, "default limit");
    SetEnabled(true);
    {
        Fixture high(20), standard(15);
        const std::initializer_list<Alternate> inventory{
            {false, 48000}, {true, 44100}, {true, 48000}, {true, 96000}, {true, 192000}};
        for (auto limit : {48000u, 96000u, 192000u, 48000u, 123u}) {
            SetMaximumSourceSampleRate(limit);
            high.Evaluate(inventory, NormalizeSourceSampleRateLimit(limit));
            standard.Evaluate(inventory, 48000);
        }
        high.Evaluate({{true, 176400}, {true, 48000}}, 48000);
        high.Evaluate({{true, 192000}, {false, 48000}}, 0);
        high.Evaluate({{false, 48000}}, 0, true); // AAC-only pass-through
        SetEnabled(false);
        high.Evaluate(inventory, 0, true);
        SetEnabled(true);

        // The pre-filter sees the complete inventory before a native bandwidth
        // filter hides 96 kHz. Nested leaf resets must not admit the downgrade.
        Alternate low{true, 48000}, best{true, 96000};
        WrapperPreReset(&high.wrapperHandle);
        WrapperPreObserve(&low, &high.wrapperHandle, nullptr);
        WrapperPreObserve(&best, &high.wrapperHandle, nullptr);
        LeafReset(&high.leafHandle);
        LeafObserve(&low, &high.leafHandle, nullptr);
        Check(!LeafAccept(&low, &high.leafHandle, nullptr) &&
              !WrapperPostAccept(&low, &high.wrapperHandle, nullptr), "reject bandwidth downgrade");
        std::thread other([&] { high.Evaluate({low}, 48000); });
        other.join();
        Check(LeafAccept(&best, &high.leafHandle, nullptr), "a second thread has independent state");

        // A limit change invalidates even the same direct (unwrapped) leaf.
        SetMaximumSourceSampleRate(48000);
        LeafReset(&high.leafHandle);
        LeafObserve(&best, &high.leafHandle, nullptr);
        LeafObserve(&low, &high.leafHandle, nullptr);
        Check(!LeafAccept(&best, &high.leafHandle, nullptr) &&
              LeafAccept(&low, &high.leafHandle, nullptr), "direct filter policy generation");
    }
    Check(!liveLeafStates && !liveWrapperStates, "balanced filter lifetimes");
    std::puts("Configured tiers, tree fallback, policy changes and thread isolation passed");
}
