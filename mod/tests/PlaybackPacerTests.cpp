#include "audio_v2/SoftwareRenderBuffer.h"

#include <cstdio>
#include <cstdlib>

using namespace ammod::audio_v2;
using Clock = PlaybackPacer;

static void Check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        std::exit(1);
    }
}

static void Refill(SoftwareRenderBuffer& buffer, UINT32 capacity) {
    const auto n = capacity - buffer.Padding();
    Check(buffer.Acquire(&buffer, n) == S_OK && buffer.Commit(&buffer, n, 0) == S_OK, "refill");
}

// Repeat a 1.5 s decoder burst and a shorter queue following a seek.
// Run the production clock, feedback and deadline calculation with simulated
// driver packets and delayed wakes. The control worker samples at 50 ms.
static void Simulate(unsigned rate, unsigned startupMs, int driftPpm) {
    constexpr unsigned capacity = 8448; // 22 ms at 384 kHz
    SoftwareRenderBuffer buffer(384000, capacity);
    Refill(buffer, capacity);
    Check(buffer.Start() == S_OK, "start");
    PumpDeadline timer;
    const unsigned block = rate >= 96000 ? 1024 : 512;
    const auto latency = rate / 80;
    std::uint64_t queued = std::uint64_t{rate} * startupMs / 1000;
    std::uint64_t submitted{};
    std::int64_t elapsed{}, native{}, worst{}, sampleAt{};
    unsigned period = 10;
    for (unsigned i = 0; i < 36000; ++i) {
        elapsed += timer.Wait100ns(elapsed, period) + (i % 5) * 1000;
        if (i == 2300) elapsed += 47 * Clock::ms;
        const auto physical = (elapsed + elapsed * driftPpm / 1000000) * rate / Clock::second;
        const auto frames = static_cast<std::uint64_t>(physical) / block * block;
        Check(frames - submitted <= queued, "never underrun the test queue");
        queued -= frames - submitted;
        submitted = frames;
        native += buffer.Tick();
        Refill(buffer, capacity);
        queued += rate / 100;
        const auto lead = Clock::Lead(submitted, rate, latency, native);
        if (elapsed >= sampleAt) {
            period = Clock::PeriodMs(lead, Clock::Time(queued, rate), false, false,
                                     Clock::Time(block, rate));
            sampleAt = elapsed + 50 * Clock::ms;
        }
        if (i == 1499) Check(std::abs(lead) < 35 * Clock::ms, "15 s startup phase");
        if (i > 100 && (i < 2300 || i > 2400)) worst = (std::max)(worst, std::abs(lead));
    }
    Check(worst < 40 * Clock::ms, "drift bounded after delayed wake");
    Check(Clock::Time(buffer.Position(), buffer.Rate()) == native, "count actual frames");
    std::printf("%u Hz start=%u ms drift=%d ppm peak=%lld us\n", rate, startupMs, driftPpm, worst/10);
}

int main() {
    constexpr auto ms = Clock::ms;
    Check(Clock::Lead(128,48000,600,0) == 0, "latency cannot underflow");
    Check(Clock::Time(192000ULL*3600*100,192000) == 360000*Clock::second, "long play");
    Check(Clock::PeriodMs(0,1500*ms,false,false,10*ms) == 10, "read-ahead is not clock error");
    Check(Clock::PeriodMs(-100*ms,80*ms,false,false,10*ms) == 9, "starvation guard");
    Check(Clock::PeriodMs(100*ms,800*ms,true,false,10*ms) == 11, "queue pressure guard");
    Check(Clock::PeriodMs(120*ms,30*ms,false,true,10*ms) == 10, "do not run ahead at EOF");
    PumpDeadline deadline;
    Check(deadline.Wait100ns(0,10)==10*ms && deadline.Wait100ns(11*ms,10)==9*ms &&
          deadline.Wait100ns(200*ms,10)==10*ms, "small wake delay compensated, long stall rebased");
    SoftwareRenderBuffer b(11025,256);
    Check(b.Start()==S_OK && b.Tick()==0, "empty pump cannot advance");
    std::int64_t advanced{};
    for(int i=0;i<100;++i) { Refill(b,256); advanced+=b.Tick(); }
    Check(advanced==Clock::second && b.Position()==11025, "fractional quantum");
    b.Stop();
    Check(b.Tick()==0 && b.Position()==11025, "stopped clock");
    Check(b.Reset()==S_OK && b.Position()==0 && b.Start()==S_OK, "seek resets clock");
    Check(b.Acquire(&b,20)==S_OK && b.Commit(&b,20,0)==S_OK &&
          b.Tick()==Clock::Time(20,11025), "short packet advances only committed time");
    for (auto rate : {44100u,48000u,88200u,96000u,176400u,192000u})
        for (auto initial : {785u,1500u})
            for (auto drift : {-180,0,180}) Simulate(rate,initial,drift);
}
