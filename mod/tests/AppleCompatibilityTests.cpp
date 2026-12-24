#include <windows.h>
#include <wrl.h>
#undef GetCurrentTime
#include "ApplePlayback.h"
#include "ApplePrivateOffsets.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
using namespace ammod::apple_private;
namespace player = ammod::apple_private::playback;
namespace wrl = Microsoft::WRL;

void Check(bool result, const char* label) {
    if (!result) {
        std::fprintf(stderr, "FAIL: %s\n", label);
        std::exit(1);
    }
}

// A real QueryInterface call exercises probe order and both player getters.
// No activation factory or running Apple Music process is needed.
template<class... Interfaces>
class TestPlayer final : public wrl::RuntimeClass<wrl::RuntimeClassFlags<wrl::WinRt>, Interfaces...> {
    using RuntimeClassT = wrl::RuntimeClass<wrl::RuntimeClassFlags<wrl::WinRt>, Interfaces...>;
    InspectableClass(L"Tests.Player", BaseTrust);
public:
    HRESULT STDMETHODCALLTYPE get_NowPlayingItem(void** value) noexcept override {
        *value = nullptr;
        ++items;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_PlayerState(void** value) noexcept override {
        *value = nullptr;
        ++states;
        return S_OK;
    }
    int items{}, states{};
};

template<class... Interfaces>
void CheckPlayer(player::PlayerAbi expected) {
    auto fake = wrl::Make<TestPlayer<Interfaces...>>();
    wrl::ComPtr<::IInspectable> object;
    winrt::check_hresult(fake.As(&object));
    const player::Player current{object.Detach(), winrt::take_ownership_from_abi};
    Check(player::DetectPlayerAbi(current) == expected, "player generation");
    Check(!current.NowPlayingItem() && !current.PlayerState() &&
          fake->items == 1 && fake->states == 1, "player getter dispatch");
}

void CheckQualityImages() {
    using namespace core_media_filter;
    const auto populate = [](std::vector<std::uint8_t>& image, unsigned simple, unsigned tree) {
        std::copy(kSimpleApplyPrologue.begin(), kSimpleApplyPrologue.end(), image.begin() + simple);
        std::copy(kTreeApplyPrologue.begin(), kTreeApplyPrologue.end(), image.begin() + tree);
    };
    constexpr auto package57 = L"AppleInc.AppleMusicWin_1.1795.14598.0_x64__nzyj5cx40ttqa";
    constexpr auto package59 = L"AppleInc.AppleMusicWin_1.1795.15106.0_x64__nzyj5cx40ttqa";
    std::vector<std::uint8_t> image(0x016B9000);
    populate(image, 0x007DC6D0, 0x007F4D90);
    const auto* build = FindBuild(image, 0x6AF259D1, package59);
    Check(build && std::wstring_view(build->packageVersion) == L"1.1795.15106.0",
          "1.7.3.59 requires both signatures and the matching image headers");
    Check(FindBuild(image, 0, package57), "upstream 1.7.3.57 signatures and exact package");
    Check(!FindBuild(image, 0, package59) && !FindBuild(image, 0, {}),
          "another package cannot use the 1.7.3.57 fallback");
    Check(!FindBuild(std::span(image).first(image.size() - 1), 0x6AF259D1, package59),
          "wrong image size");
    Check(!FindBuild(std::span(image).first(0x007F4D9F), 0, package57),
          "truncated second signature");
    for (auto index : {0x007DC6D0u, 0x007F4D9Fu}) {
        image[index] ^= 1;
        Check(!FindBuild(image, 0x6AF259D1, package59) && !FindBuild(image, 0, package57),
              "mismatch of either signature disables the quality filter");
        image[index] ^= 1;
    }
    image.resize(0x016B7000);
    populate(image, 0x007DC3A0, 0x007F4A60);
    Check(FindBuild(image, 0x6AC9C301, {}) && !FindBuild(image, 0, {}), "1.7.0 image guards");
    populate(image, 0x006CA8E0, 0x006E2F10);
    Check(FindBuild(image, 0, {}), "legacy image");
}
} // namespace

int main() {
    winrt::init_apartment();
    using namespace player::abi;
    CheckPlayer<IPlayer>(player::PlayerAbi::Legacy);
    CheckPlayer<IPlayerV170>(player::PlayerAbi::Modern);
    CheckPlayer<IPlayerV173>(player::PlayerAbi::Modern173);
    CheckPlayer<IPlayer, IPlayerV170, IPlayerV173>(player::PlayerAbi::Modern173);
    Check(player::DetectPlayerAbi(winrt::box_value(1)) == player::PlayerAbi::Unknown,
          "unsupported player");
    CheckQualityImages();
    using agent_stack::MatchesLocalSeekReset;
    Check(MatchesLocalSeekReset(0x43713A, 0x86C0E3, 0xB66F81) &&
          MatchesLocalSeekReset(0x43713A, 0x86C0E3, 0xB67044), "both 1.7.3 local seek paths");
    Check(MatchesLocalSeekReset(0x40B9FA, 0x82F6BC, 0xB1E972) &&
          MatchesLocalSeekReset(0x435FE6, 0x8669AB, 0xB5BCA1) &&
          MatchesLocalSeekReset(0x435FE6, 0x8669AB, 0xB5BDD8), "earlier local seek paths");
    Check(!MatchesLocalSeekReset(0x43713A, 0x8669AB, 0xB66F81) &&
          !MatchesLocalSeekReset(0x43713A, 0x86C0E3, 0xB66F82) &&
          !MatchesLocalSeekReset(0, 0, 0), "mixed or unknown reset frames");
    std::puts("Apple player, quality filter and local seek compatibility passed");
}
