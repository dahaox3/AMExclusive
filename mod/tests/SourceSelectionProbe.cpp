// Explicit offline replay against an array of Apple alternates in an isolated
// host. Apple's named subtype filter identifies ALAC/QLAC. Apply the fork's
// Selection policy to its output without hooks or private object layouts.
#include "LosslessQualityLock.h"
#include "LosslessQualityPolicy.h"
#include <vector>

namespace {
std::wstring probeLog;
template<class T>
T Export(HMODULE dll, const char* name) {
    return reinterpret_cast<T>(GetProcAddress(dll, name));
}
struct Objects {
    void(__cdecl* release)(const void*);
    void* values[8]{};
    unsigned count{};
    void* Keep(void* p) { values[count++] = p; return p; }
    ~Objects() { while (count) if (auto p = values[--count]) release(p); }
};
}

extern "C" __declspec(dllexport) const wchar_t* SourceSelectionProbeLog() { return probeLog.c_str(); }

extern "C" __declspec(dllexport) int SelectAppleSources(void* input, unsigned limit, void** output) {
    using namespace ammod::quality;
    probeLog.clear();
    if (output) *output = nullptr;
    if (!input || !output || !IsSourceSampleRateLimit(limit)) return -1;
    auto media = GetModuleHandleW(L"CoreMedia.dll");
    auto cf = GetModuleHandleW(L"CoreFoundation.dll");
    if (!media || !cf) return -2;
    using Factory = int(__cdecl*)(void*, void**);
    using Add = int(__cdecl*)(void*, void*);
    using Init = int(__cdecl*)(void*, void*, void*, void*, void**);
    using CopyProp = int(__cdecl*)(void*, void*, void*, void**);
    auto create = Export<Factory>(media, "FigAlternateSelectionBossCreate");
    auto add = Export<Add>(media, "FigAlternateSelectionBossAddFilter");
    auto init = Export<Init>(media, "FigAlternateSelectionBossInitializeAlternateList");
    auto copy = Export<CopyProp>(media, "FigAlternateSelectionBossCopyProperty");
    auto property = Export<void**>(media, "kFigAlternateSelectionBossProperty_FilteredAlternateList");
    auto subtype = Export<SubtypeFactory>(media, "FigAlternateAllowableMediaSubtypeFilterCreate");
    auto getRate = Export<double(__cdecl*)(void*)>(media, "FigAlternateGetMaxAudioSampleRate");
    auto number = Export<void*(__cdecl*)(void*, int, const void*)>(cf, "CFNumberCreate");
    auto array = Export<void*(__cdecl*)(void*, const void**, std::int64_t, const void*)>(cf, "CFArrayCreate");
    auto count = Export<std::int64_t(__cdecl*)(const void*)>(cf, "CFArrayGetCount");
    auto get = Export<void*(__cdecl*)(const void*, std::int64_t)>(cf, "CFArrayGetValueAtIndex");
    auto type = Export<std::uint64_t(__cdecl*)(const void*)>(cf, "CFGetTypeID");
    auto arrayType = Export<std::uint64_t(__cdecl*)()>(cf, "CFArrayGetTypeID");
    auto callbacks = GetProcAddress(cf, "kCFTypeArrayCallBacks");
    auto release = Export<void(__cdecl*)(const void*)>(cf, "CFRelease");
    if (!create || !add || !init || !copy || !property || !*property || !subtype || !getRate ||
        !number || !array || !count || !get || !type || !arrayType || !callbacks ||
        !release || type(input) != arrayType()) return -3;
    Objects owned{release};
    const int alac = 0x616c6163, qlac = 0x716c6163;
    const void* codecs[]{owned.Keep(number(nullptr, 3, &alac)), owned.Keep(number(nullptr, 3, &qlac))};
    if (!codecs[0] || !codecs[1]) return -4;
    auto allowed = owned.Keep(array(nullptr, codecs, 2, callbacks));
    void *filter{}, *boss{}, *list{};
    if (!allowed || subtype(nullptr, allowed, nullptr, &filter) != 0 || !filter) return -5;
    owned.Keep(filter);
    if (create(nullptr, &boss) != 0 || !boss) return -6;
    owned.Keep(boss);
    if (add(boss, filter) != 0 || init(boss, input, nullptr, nullptr, nullptr) != 0 ||
        copy(boss, *property, nullptr, &list) != 0 || !list) return -7;
    owned.Keep(list);

    Selection selection{limit, 0};
    const auto losslessCount = count(list);
    for (std::int64_t i = 0; i < losslessCount; ++i) selection.Observe(true, getRate(get(list, i)));
    std::vector<const void*> selected;
    auto candidates = losslessCount ? list : input;
    const auto size = count(candidates);
    for (std::int64_t i = 0; i < size; ++i) {
        auto alt = get(candidates, i);
        if (!losslessCount || selection.Accept(true, getRate(alt))) selected.push_back(alt);
    }
    *output = array(nullptr, selected.data(), static_cast<std::int64_t>(selected.size()), callbacks);
    probeLog = L"ceiling=" + std::to_wstring(limit) + L" bestRate=" + std::to_wstring(selection.bestRate);
    return *output ? 0 : -8;
}
