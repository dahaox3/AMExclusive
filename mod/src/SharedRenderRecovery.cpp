#include "SharedRenderRecovery.h"
#include "output_device/AsioDevices.h"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ks.h>
#include <ksmedia.h>
#include <wrl/client.h>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <utility>

namespace ammod::handoff {
using Microsoft::WRL::ComPtr;

bool Ticket::Wait(DWORD milliseconds) const noexcept {
    const auto until = GetTickCount64() + milliseconds;
    while (!Cancelled()) {
        const auto now = GetTickCount64();
        if (now >= until) return true;
        Sleep(static_cast<DWORD>((std::min)(until - now, 10ULL)));
    }
    return false;
}

namespace {
std::wstring Hex(HRESULT hr) {
    wchar_t value[16]{};
    swprintf_s(value, L"0x%08lX", static_cast<unsigned long>(hr));
    return value;
}

ComPtr<IMMDevice> Match(const std::wstring& route) {
    using namespace output_device;
    if (!IsAsioRoute(route)) return {};
    const auto drivers = EnumerateAsioDevices();
    std::wstring name;
    for (const auto& driver : drivers)
        if (!_wcsicmp(route.c_str() + kAsioPrefix.size(), driver.clsid.c_str())) name = driver.name;
    if (name.empty() || std::count_if(drivers.begin(), drivers.end(), [&](const auto& driver) {
            return !_wcsicmp(driver.name.c_str(), name.c_str());
        }) != 1) return {};

    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDeviceCollection> devices;
    UINT count{};
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices)) ||
        FAILED(devices->GetCount(&count))) return {};
    ComPtr<IMMDevice> match;
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        ComPtr<IPropertyStore> properties;
        if (FAILED(devices->Item(i, &device)) ||
            FAILED(device->OpenPropertyStore(STGM_READ, &properties))) return {};
        PROPVARIANT value{};
        const auto hr = properties->GetValue(PKEY_DeviceInterface_FriendlyName, &value);
        const bool same = SUCCEEDED(hr) && value.vt == VT_LPWSTR && value.pwszVal &&
            !_wcsicmp(DeviceName(value.pwszVal).data(), name.c_str());
        PropVariantClear(&value);
        if (FAILED(hr)) return {};
        if (same) {
            if (match) return {};
            match = device;
        }
    }
    return match;
}

struct Stream final {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    ComPtr<IAudioClock> clock;
    UINT32 frames{};
    WORD align{};
    bool running{};

    ~Stream() { if (running) client->Stop(); }

    HRESULT Submit(UINT32 n) const noexcept {
        BYTE* data{};
        const auto hr = render->GetBuffer(n, &data);
        if (FAILED(hr)) return hr;
        if (data) ZeroMemory(data, static_cast<std::size_t>(n) * align);
        return render->ReleaseBuffer(n, AUDCLNT_BUFFERFLAGS_SILENT);
    }
    HRESULT Start(const Ticket& ticket) noexcept {
        HRESULT hr = client->GetBufferSize(&frames);
        if (FAILED(hr)) return hr;
        if (!frames || !align) return E_UNEXPECTED;
        if (FAILED(hr = client->GetService(IID_PPV_ARGS(&render))) ||
            FAILED(hr = client->GetService(IID_PPV_ARGS(&clock))) ||
            FAILED(hr = Submit(frames))) return hr;
        if (ticket.Cancelled()) return E_ABORT;
        hr = client->Start();
        running = SUCCEEDED(hr);
        return hr;
    }
    HRESULT Refill(unsigned& count) const noexcept {
        UINT32 padding{};
        HRESULT hr = client->GetCurrentPadding(&padding);
        if (FAILED(hr)) return hr;
        if (padding > frames) return E_UNEXPECTED;
        if (padding == frames) return S_FALSE;
        hr = Submit(frames - padding);
        if (SUCCEEDED(hr)) ++count;
        return hr;
    }
};

HRESULT Observe(IMMDevice* device, const Ticket& ticket, Sample& s) noexcept {
    Stream stream;
    HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void**>(stream.client.GetAddressOf()));
    if (FAILED(hr)) return hr;
    WAVEFORMATEX* mix{};
    hr = stream.client->GetMixFormat(&mix);
    if (FAILED(hr)) return hr;
    s.rate = mix->nSamplesPerSec;
    stream.align = mix->nBlockAlign;
    hr = stream.client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_NOPERSIST,
                                    1000000, 0, mix, nullptr);
    CoTaskMemFree(mix);
    if (FAILED(hr) || FAILED(hr = stream.Start(ticket))) return hr;
    if (FAILED(hr = stream.clock->GetFrequency(&s.frequency))) return hr;
    if (!s.frequency) return E_UNEXPECTED;
    if (!ticket.Wait(40)) return E_ABORT;
    // Discard the first engine period. Some drivers consume one period then stop.
    unsigned warmup{};
    if (FAILED(hr = stream.Refill(warmup))) return hr;
    const auto start = GetTickCount64();
    UINT64 first{}, last{};
    do {
        if (ticket.Cancelled()) return E_ABORT;
        if (FAILED(hr = stream.Refill(s.refills))) return hr;
        UINT64 position{};
        hr = stream.clock->GetPosition(&position, nullptr);
        if (FAILED(hr)) return hr;
        if (hr == S_OK) {
            if (!s.observations) first = position;
            else if (position < last) return E_UNEXPECTED;
            ++s.observations;
            last = position;
            s.ticks = last - first;
        }
        s.elapsed = GetTickCount64() - start;
        if (Classify(s) == Progress::Moving) break;
        if (s.elapsed >= 400) break;
        Sleep(10);
    } while (true);
    return S_OK;
}

// Only two independently stalled clocks on an unambiguous endpoint reach
// here. There is no fallback to another device, format conversion or reset of
// any system setting. Keep the exclusive stream short and entirely silent.
HRESULT Restore(IMMDevice* device, unsigned rate, const Ticket& ticket) noexcept {
    if (rate < 8000 || rate > 384000) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    Stream stream;
    HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void**>(stream.client.GetAddressOf()));
    if (FAILED(hr)) return hr;
    WAVEFORMATEX* mix{};
    if (FAILED(hr = stream.client->GetMixFormat(&mix))) return hr;
    const bool same = mix->nSamplesPerSec == rate && mix->nChannels == 2;
    CoTaskMemFree(mix);
    if (!same) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    WAVEFORMATEXTENSIBLE pcm{};
    auto& f = pcm.Format;
    f.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.nChannels = 2;
    f.nSamplesPerSec = rate;
    f.cbSize = sizeof(pcm) - sizeof(f);
    pcm.dwChannelMask = KSAUDIO_SPEAKER_STEREO;
    pcm.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
    for (WORD bits : {WORD{16}, WORD{24}, WORD{32}}) {
        f.wBitsPerSample = bits;
        f.nBlockAlign = bits / 4;
        f.nAvgBytesPerSec = rate * f.nBlockAlign;
        pcm.Samples.wValidBitsPerSample = bits == 32 ? 24 : bits;
        if (stream.client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &f, nullptr) == S_OK) {
            stream.align = f.nBlockAlign;
            break;
        }
    }
    if (!stream.align) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    if (ticket.Cancelled()) return E_ABORT;
    constexpr REFERENCE_TIME duration = 200000;
    hr = stream.client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, duration, duration, &f, nullptr);
    if (FAILED(hr) || FAILED(hr = stream.Start(ticket))) return hr;
    unsigned refills{};
    const auto start = GetTickCount64();
    while (GetTickCount64() - start < 150) {
        if (!ticket.Wait(5)) return E_ABORT;
        if (FAILED(hr = stream.Refill(refills))) return hr;
    }
    hr = stream.client->Stop();
    if (SUCCEEDED(hr)) stream.running = false;
    return hr;
}

struct Request {
    std::wstring route;
    DWORD pid{};
};
struct Worker {
    HANDLE thread{};
    Logger log{};
    std::mutex mutex;
    std::condition_variable wake;
    std::atomic<std::uint64_t> generation{};
    Request pending;
    bool finishing{};
};
Worker worker;

bool Released(DWORD pid, const Ticket& ticket) noexcept {
    if (!pid) return true;
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process) return GetLastError() == ERROR_INVALID_PARAMETER;
    const auto deadline = GetTickCount64() + 1000;
    DWORD wait = WAIT_TIMEOUT;
    while (wait == WAIT_TIMEOUT && !ticket.Cancelled() && GetTickCount64() < deadline)
        wait = WaitForSingleObject(process, 25);
    CloseHandle(process);
    return wait == WAIT_OBJECT_0;
}

DWORD WINAPI WorkerMain(void*) {
    const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com)) {
        worker.log(L"ASIO handoff COM unavailable " + Hex(com));
        return 1;
    }
    for (;;) {
        std::unique_lock lock(worker.mutex);
        worker.wake.wait(lock, [] { return worker.finishing || !worker.pending.route.empty(); });
        if (worker.pending.route.empty()) break;
        const auto task = std::exchange(worker.pending, Request{});
        Ticket ticket{worker.generation, worker.generation.load()};
        lock.unlock();
        try {
            // A seek or a rate change normally reopens immediately. Coalesce
            // such transitions, and do not touch a driver still held on exit.
            if (!ticket.Wait(400)) continue;
            if (!Released(task.pid, ticket)) {
                if (!ticket.Cancelled()) worker.log(L"ASIO handoff skipped: owner still running");
                continue;
            }
            if (!ticket.Cancelled()) Run(task.route, ticket, worker.log);
        } catch (...) {
            worker.log(L"ASIO handoff unexpected error");
        }
    }
    CoUninitialize();
    return 0;
}
} // namespace

Outcome Run(const std::wstring& route, const Ticket& ticket, Logger log) {
    if (ticket.Cancelled()) return Outcome::Cancelled;
    auto device = Match(route);
    if (!device) {
        log(L"ASIO handoff skipped: no unique matching Windows output");
        return Outcome::Unverified;
    }
    unsigned probes{};
    auto probe = [&]() {
        Sample sample;
        sample.error = Observe(device.Get(), ticket, sample);
        // A rate change can invalidate an existing Windows audio client.
        // Retry the first observation on the very same endpoint once. An
        // invalidated client by itself never permits an exclusive recovery.
        if (++probes == 1 && sample.error == AUDCLNT_E_DEVICE_INVALIDATED && ticket.Wait(120)) {
            auto reopened = Match(route);
            LPWSTR oldId{}, newId{};
            const bool same = reopened && SUCCEEDED(device->GetId(&oldId)) &&
                SUCCEEDED(reopened->GetId(&newId)) && oldId && newId && !wcscmp(oldId, newId);
            CoTaskMemFree(oldId);
            CoTaskMemFree(newId);
            if (same && !ticket.Cancelled()) {
                log(L"ASIO handoff shared client invalidated, retrying same endpoint");
                device = std::move(reopened);
                sample = {};
                sample.error = Observe(device.Get(), ticket, sample);
            }
        }
        sample.result = ticket.Cancelled() ? Progress::Cancelled : Classify(sample);
        log(L"ASIO handoff shared mixHz=" + std::to_wstring(sample.rate) +
            L" elapsedMs=" + std::to_wstring(sample.elapsed) +
            L" ticks=" + std::to_wstring(sample.ticks) +
            L" frequency=" + std::to_wstring(sample.frequency) +
            L" refills=" + std::to_wstring(sample.refills) +
            L" observations=" + std::to_wstring(sample.observations) +
            L" result=" + Hex(sample.error));
        return sample;
    };
    auto restore = [&](unsigned rate) {
        const auto hr = Restore(device.Get(), rate, ticket);
        log(L"ASIO handoff two stalled clocks, silent WASAPI result=" + Hex(hr));
        return hr;
    };
    auto result = Check(ticket, probe, restore);
    const auto label = result == Outcome::Healthy ? L"healthy" :
        result == Outcome::Recovered ? L"recovered" :
        result == Outcome::Cancelled ? L"cancelled" :
        result == Outcome::RecoveryFailed ? L"recovery failed" : L"unverified";
    log(std::wstring(L"ASIO handoff ") + label);
    return result;
}

void StartWorker(Logger log) {
    worker.log = log;
    worker.thread = CreateThread(nullptr, 0, WorkerMain, nullptr, 0, nullptr);
    if (!worker.thread) log(L"ASIO handoff worker unavailable");
}

void Cancel() {
    std::lock_guard lock(worker.mutex);
    if (worker.finishing) return;
    ++worker.generation;
    worker.pending = {};
}

void Schedule(const std::wstring& route, DWORD pid) {
    if (!output_device::IsAsioRoute(route)) return;
    std::lock_guard lock(worker.mutex);
    if (worker.finishing) return;
    ++worker.generation;
    worker.pending = {route, pid};
    worker.wake.notify_one();
}

void FinishWorker() {
    if (!worker.thread) return;
    {
        std::lock_guard lock(worker.mutex);
        worker.finishing = true;
        worker.wake.notify_one();
    }
    // Broker is about to exit. A blocked device API must not keep the
    // single-instance companion alive indefinitely.
    if (WaitForSingleObject(worker.thread, 4500) != WAIT_OBJECT_0)
        worker.log(L"ASIO handoff worker still pending at shutdown");
    CloseHandle(worker.thread);
}
} // namespace ammod::handoff
