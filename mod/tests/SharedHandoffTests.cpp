#include "SharedRenderRecovery.h"

#include <array>
#include <cstdio>
#include <cstdlib>

using namespace ammod::handoff;

static void Require(bool ok, const char* what) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); std::exit(1); }
}

int main() {
    Require(DeviceName(L"4- USB Audio DAC") == L"USB Audio DAC" &&
            DeviceName(L"11- USB Audio DAC") == L"USB Audio DAC" &&
            DeviceName(L"USB Audio DAC 2") != L"USB Audio DAC" &&
            DeviceName(L"USB Audio") != L"USB Audio DAC" &&
            DeviceName(L"X- USB Audio DAC") != L"USB Audio DAC", "exact device identity");
    Sample flat{Progress::Stalled,S_OK,44100,26,0,400,0,352800};
    Sample moving{Progress::Moving,S_OK,44100,10,8,130,45864,352800};
    Sample unknown{};
    Require(Classify(flat)==Progress::Stalled && Classify(moving)==Progress::Moving,
            "independent clock and buffer measurements");
    for (int k=0; k<9; ++k) {
        auto x=flat;
        if (k==0) x.refills=1;
        if (k==1) x.ticks=1;
        if (k==2) x.error=E_FAIL;
        if (k==3) x.observations=3;
        if (k==4) x.elapsed=100;
        if (k==5) x.rate=0;
        if (k==6) x.frequency=0;
        if (k==7) { x.ticks=100; x.refills=10; }
        if (k==8) { x.ticks=10000000; x.refills=10; }
        Require(Classify(x)==Progress::Unknown,"ambiguous observations must not reset");
    }
    auto changed=flat;
    changed.rate=48000;
    auto run=[&](std::array<Sample,3> readings, int cancelAfter, HRESULT hr,
                 int expectedReads, int expectedResets, Outcome expected) {
        std::atomic<std::uint64_t> generation{cancelAfter==0 ? 2u : 1u};
        int reads{}, resets{};
        const auto outcome = Check(Ticket{generation,1}, [&] {
            Require(reads<3, "at most three shared probes");
            const auto reading=readings[reads++];
            if (reads==cancelAfter) ++generation;
            return reading;
        }, [&](unsigned rate) {
            Require(rate==44100 && reads==2, "only restore the confirmed mix rate");
            ++resets;
            if (cancelAfter==4) ++generation;
            return hr;
        });
        Require(reads==expectedReads && resets==expectedResets && outcome==expected,
                "bounded handoff and correct verification result");
    };
    run({moving,flat,flat},-1,S_OK,1,0,Outcome::Healthy);
    run({flat,moving,flat},-1,S_OK,2,0,Outcome::Healthy);
    run({unknown,flat,flat},-1,S_OK,1,0,Outcome::Unverified);
    run({flat,changed,flat},-1,S_OK,2,0,Outcome::Unverified);
    run({flat,unknown,flat},-1,S_OK,2,0,Outcome::Unverified);
    run({flat,flat,moving},-1,S_OK,3,1,Outcome::Recovered);
    run({flat,flat,flat},-1,S_OK,3,1,Outcome::RecoveryFailed);
    run({flat,flat,unknown},-1,S_OK,3,1,Outcome::RecoveryFailed);
    run({flat,flat,moving},-1,E_FAIL,2,1,Outcome::RecoveryFailed);
    for (int i=0;i<=3;++i)
        run({flat,flat,moving},i,S_OK,i,i==3 ? 1 : 0,Outcome::Cancelled);
    run({flat,flat,moving},4,S_OK,2,1,Outcome::Cancelled);
    std::puts("Shared handoff: stall, recovery, contention, cancellation and verification passed.");
}
