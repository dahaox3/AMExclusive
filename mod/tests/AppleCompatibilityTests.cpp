// Synthetic COM getter tests never activate Apple Music. Pass a WinMD directory
// explicitly to exercise the real metadata reader in an isolated process.
#include "WinRtPlaybackGetter.h"
#include <roapi.h>
#include <wrl.h>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <initializer_list>

namespace {
void Check(bool condition, const char* label) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", label);
        std::exit(1);
    }
}

struct __declspec(uuid("EA95D760-FA15-46E5-AEE5-FD1B09FD6564")) TestInterface : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE NotUsed() = 0;
    virtual HRESULT STDMETHODCALLTYPE get_QueueId(UINT64*) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Playing(unsigned char*) = 0;
};

class TestPlayer final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::WinRt>, TestInterface> {
    InspectableClass(L"Tests.Player", BaseTrust);
public:
    HRESULT STDMETHODCALLTYPE NotUsed() override { return E_UNEXPECTED; }
    HRESULT STDMETHODCALLTYPE get_QueueId(UINT64* result) override {
        *result = 0x100000017ull;
        ++calls;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_Playing(unsigned char* result) override {
        *result = 1;
        ++calls;
        return S_OK;
    }
    int calls{};
};

void CheckDispatch() {
    using ammod::playback::InvokeGetter;
    auto player = Microsoft::WRL::Make<TestPlayer>();
    Check(player.Get() != nullptr, "create test player");
    AmWinRtMethodBinding binding{__uuidof(TestInterface), 7u, true};
    UINT64 id{};
    Check(InvokeGetter(player.Get(), binding, &id) == S_OK && id == 0x100000017ull,
          "dispatch a resolved 64-bit getter");
    binding.vtableSlot = 8;
    unsigned char playing{};
    Check(InvokeGetter(player.Get(), binding, &playing) == S_OK && playing == 1,
          "dispatch a resolved Boolean getter");
    binding.valid = false;
    Check(InvokeGetter(player.Get(), binding, &playing) == E_NOINTERFACE, "unresolved binding");
    binding.valid = true;
    binding.vtableSlot = 5;
    Check(InvokeGetter(player.Get(), binding, &playing) == E_NOINTERFACE, "reject IInspectable slots");
    binding.vtableSlot = 8;
    binding.iid = GUID_NULL;
    Check(InvokeGetter(player.Get(), binding, &playing) == E_NOINTERFACE &&
          player->calls == 2, "unknown interface never calls a getter");
}

void CheckBindings(const wchar_t* directory, bool expected, bool fixture) {
    AmWinRtPlaybackBindings b{};
    b.playerCurrent.valid = true;
    Check(AmResolveWinRtPlaybackBindings(directory, &b) == expected,
          "metadata resolution result");
    for (const auto& method : {b.playerCurrent, b.playerState, b.nowPlayingItem,
                               b.isPlaying, b.isPaused, b.playQueueItemId}) {
        Check(expected ? method.valid && method.vtableSlot >= 6 && method.iid != GUID_NULL
                       : !method.valid && method.vtableSlot == 0 && method.iid == GUID_NULL,
              "bindings must be complete or cleared");
    }
    if (expected) {
        std::printf("WinMD getter slots: %u %u %u %u %u %u\n",
                    b.playerCurrent.vtableSlot, b.playerState.vtableSlot,
                    b.nowPlayingItem.vtableSlot, b.isPlaying.vtableSlot,
                    b.isPaused.vtableSlot, b.playQueueItemId.vtableSlot);
        if (fixture) {
            Check(b.playerCurrent.vtableSlot == 7 && b.playerState.vtableSlot == 8 &&
                  b.nowPlayingItem.vtableSlot == 6 && b.isPlaying.vtableSlot == 7 &&
                  b.isPaused.vtableSlot == 6 && b.playQueueItemId.vtableSlot == 6 &&
                  b.playerState.iid.Data1 == 0xA0123002, "fixture IID and reordered getters");
        }
    }
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    Check(SUCCEEDED(RoInitialize(RO_INIT_MULTITHREADED)), "RoInitialize");
    CheckDispatch();
    Check(!AmResolveWinRtPlaybackBindings(nullptr, nullptr), "reject null output");
    CheckBindings(L".\\AMExclusiveTests-NonexistentMetadata", false, false);
    if (argc > 1) {
        const bool bad = argc > 2 && std::wcscmp(argv[2], L"--invalid") == 0;
        const bool fixture = argc > 2 && std::wcscmp(argv[2], L"--fixture") == 0;
        CheckBindings(argv[1], !bad, fixture);
    }
    RoUninitialize();
    std::puts("Playback getter dispatch and metadata validation passed");
}
