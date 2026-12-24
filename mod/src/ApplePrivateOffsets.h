#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

// Apple-private ABI inventory for supported Apple Music x64 builds. Each entry
// records its role and the required fingerprint. Public API constants live
// elsewhere; private RVAs, object fields, call-stack fingerprints and observed
// binary layouts are kept here so a package update has one review surface.
namespace ammod::apple_private {

namespace verified_build {
inline constexpr wchar_t kAppleMusicFileVersion[] = L"1.6.4.90 / 1.7.0.155 / 1.7.3.57 / 1.7.3.59";
inline constexpr wchar_t kPackageVersion[] = L"1.1540.23042.0 / 1.1792.39682.0 / 1.1795.14598.0 / 1.1795.15106.0";
inline constexpr wchar_t kArchitecture[] = L"x64";
} // namespace verified_build

namespace core_media_filter {
inline constexpr std::size_t kFilterClassTable = 0x18;
inline constexpr std::size_t kClassTableMethods = 0x10;
inline constexpr std::size_t kSimpleApplySlot = 0x18;
inline constexpr std::size_t kTreeApplySlot = 0x20;
inline constexpr std::size_t kSimplePredicate = 0x40;
inline constexpr std::size_t kTreeChildren = 0x30;
inline constexpr std::size_t kTreeFallback = 0x38;
inline constexpr std::size_t kStrictContext = 0x68;
// Constructor fingerprint for the verified AllowableMediaSubtypes simple filter.
// A different priority/callback shape means the private ABI has drifted.
inline constexpr std::uint32_t kStrictConstructorPriority = 0x375;
// Fingerprint: the method-table slots above must resolve to these CoreMedia RVAs.
inline constexpr std::uintptr_t kSimpleApplyRva = 0x006CA8E0;
inline constexpr std::uintptr_t kTreeApplyRva = 0x006E2F10;
// The first 16 bytes at both RVAs must match the same build before use.
inline constexpr std::size_t kPrologueBytes = 16;
inline constexpr std::array<std::uint8_t, kPrologueBytes> kSimpleApplyPrologue{
    0x48, 0x8B, 0xC4, 0x55, 0x56, 0x57, 0x48, 0x8D,
    0x68, 0xA1, 0x48, 0x81, 0xEC, 0xB0, 0x00, 0x00};
inline constexpr std::array<std::uint8_t, kPrologueBytes> kTreeApplyPrologue{
    0x4C, 0x89, 0x4C, 0x24, 0x20, 0x4C, 0x89, 0x44,
    0x24, 0x18, 0x48, 0x89, 0x54, 0x24, 0x10, 0x48};

struct Build {
    const wchar_t* packageVersion;
    std::uintptr_t simpleApplyRva;
    std::uintptr_t treeApplyRva;
    std::uint32_t timestamp;
    std::uint32_t imageSize;
    std::wstring_view requiredPackage{};
};
// 1.1792: verified against CoreMedia SHA-256
// 40736bc27ae049408e3a54ec40d7279df002e69282dd729c09c725be34e0ed4a.
// Factory-created simple/tree filters expose these entries in their method
// tables. Constructor and Apply disassembly retain the field/callback layout
// above; both recorded prologues must still match before either is hooked.
inline constexpr std::array<Build, 4> kBuilds{{
    {L"1.1540.23042.0", kSimpleApplyRva, kTreeApplyRva, 0, 0},
    {L"1.1792.39682.0", 0x007DC3A0, 0x007F4A60, 0x6AC9C301, 0x016B7000},
    // Upstream 1.92 provides the two signatures for 1.7.3.57 without PE
    // metadata. Limit that entry to its exact package so it cannot also
    // accept a changed 1.7.3.59 image at the same RVAs.
    {L"1.1795.14598.0", 0x007DC6D0, 0x007F4D90, 0, 0,
     L"AppleInc.AppleMusicWin_1.1795.14598.0_x64__nzyj5cx40ttqa"},
    // 1.7.3.59 CoreMedia 1.2 (3365.14), SHA-256
    // a05c2feb23981a88f085d7f34a1ab2a88b2ff4074c43f38446c91f5b65246d0f
    {L"1.1795.15106.0", 0x007DC6D0, 0x007F4D90, 0x6AF259D1, 0x016B9000},
}};

inline const Build* FindBuild(std::span<const std::uint8_t> image,
                              std::uint32_t timestamp, std::wstring_view package) noexcept {
    const auto matches = [&](std::uintptr_t rva, const auto& signature) {
        return rva <= image.size() && signature.size() <= image.size() - rva &&
               std::memcmp(image.data() + rva, signature.data(), signature.size()) == 0;
    };
    for (const auto& build : kBuilds) {
        if (build.timestamp && build.timestamp != timestamp) continue;
        if (build.imageSize && build.imageSize != image.size()) continue;
        if (!build.requiredPackage.empty() && build.requiredPackage != package) continue;
        if (matches(build.simpleApplyRva, kSimpleApplyPrologue) &&
            matches(build.treeApplyRva, kTreeApplyPrologue)) return &build;
    }
    return nullptr;
}
} // namespace core_media_filter

namespace agent_stack {
// Fingerprint for the AMPLibraryAgent.exe local-file seek path calling
// AudioConverterReset (the hook DLL's host image, resolved through
// GetModuleHandleW(nullptr)). These are image-relative return-address RVAs,
// not absolute process addresses. The third frame has two observed compiler
// paths. Each RVA sits directly after an E8 CALL in the verified build.
inline constexpr std::size_t kLocalSeekResetFrames = 3;

struct LocalSeekFingerprint final {
    std::uintptr_t frame0;
    std::uintptr_t frame1;
    std::array<std::uintptr_t, 2> frame2;
};

inline constexpr std::array<LocalSeekFingerprint, 4> kLocalSeekFingerprints{{
    {0x0040B9FA, 0x0082F6BC, {0x00B1E8AD, 0x00B1E972}}, // 1.6.4.90
    {0x00435FE6, 0x008669AB, {0x00B5BCA1, 0x00B5BD64}}, // 1.7.0.155
    {0x00435FE6, 0x008669AB, {0x00B5BD15, 0x00B5BDD8}}, // 1.7.0.156 (static)
    // Upstream 1.7.3.57 candidate, also checked statically on 1.7.3.59.
    {0x0043713A, 0x0086C0E3, {0x00B66F81, 0x00B67044}},
}};

inline bool MatchesLocalSeekReset(std::uintptr_t frame0, std::uintptr_t frame1,
                                  std::uintptr_t frame2) noexcept {
    for (const auto& fingerprint : kLocalSeekFingerprints) {
        if (frame0 == fingerprint.frame0 && frame1 == fingerprint.frame1 &&
            (frame2 == fingerprint.frame2[0] || frame2 == fingerprint.frame2[1])) return true;
    }
    return false;
}
} // namespace agent_stack

namespace audio_converter_property {
inline constexpr std::uint32_t kCursor = 0x63706563; // 'cpec'
inline constexpr std::uint32_t kCurrentInputDescription = 0x61636964; // 'acid'
inline constexpr std::uint32_t kCurrentOutputDescription = 0x61636F64; // 'acod'
} // namespace audio_converter_property

namespace alac_cookie {
// ALACSpecificConfig can appear bare, after an atom header, or after two atom
// headers. Fingerprint: supported bit depth/channels/rate sanity checks at use.
inline constexpr std::array<std::uint32_t, 3> kCandidateOffsets{0, 12, 24};
inline constexpr std::uint32_t kConfigBytes = 24;
inline constexpr std::uint32_t kBitDepth = 5;
inline constexpr std::uint32_t kChannels = 9;
inline constexpr std::uint32_t kSampleRate = 20;
} // namespace alac_cookie

} // namespace ammod::apple_private
