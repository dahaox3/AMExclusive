// Explicit silence-only hardware regression. Never run by unattended CTest.
#include "audio_v2/AudioCoreCoordinator.h"
#include "SharedClockCheck.h"
#include "SharedRenderRecovery.h"
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include <stdexcept>

using namespace ammod::audio_v2;
void Require(bool ok, const char* stage) { if(!ok) throw std::runtime_error(stage); }
void Verify(HRESULT hr, const char* stage) {
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s result=0x%08lx\n", stage, static_cast<unsigned long>(hr));
        throw std::runtime_error(stage);
    }
}
struct Silence final : IIntegerPcmSource {
    HRESULT Fill(std::int32_t* data,std::uint32_t frames,std::uint32_t& written,bool& eos) noexcept override {
        std::memset(data,0,frames*2*sizeof(*data)); written=frames; eos=false; return S_OK;
    }
};
struct VideoClient {
    IMMDeviceEnumerator* enumerator{}; IMMDevice* device{};
    IAudioClient* client{}; IAudioRenderClient* render{};
    UINT32 frames{}, mixRate{};
    ~VideoClient() {
        if(client) client->Stop();
        if(render) render->Release(); if(client) client->Release();
        if(device) device->Release(); if(enumerator) enumerator->Release();
    }
    void Open(const wchar_t* endpoint) {
        Require(SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(&enumerator))),"video enumerator");
        Require(SUCCEEDED(enumerator->GetDevice(endpoint,&device)),"video endpoint");
        Require(SUCCEEDED(device->Activate(__uuidof(IAudioClient),CLSCTX_ALL,nullptr,reinterpret_cast<void**>(&client))),"video activate");
        WAVEFORMATEX* format{}; Require(SUCCEEDED(client->GetMixFormat(&format)),"video format");
        mixRate = format->nSamplesPerSec;
        const auto initialized=client->Initialize(AUDCLNT_SHAREMODE_SHARED,AUDCLNT_STREAMFLAGS_NOPERSIST,
                                                  1000000,0,format,nullptr);
        CoTaskMemFree(format); Verify(initialized,"video shared Initialize after music pause");
        Require(SUCCEEDED(client->GetService(IID_PPV_ARGS(&render))),"video render service");
        BYTE* data{};
        Require(SUCCEEDED(client->GetBufferSize(&frames)),"video buffer size");
        Require(SUCCEEDED(render->GetBuffer(frames,&data)),"video get buffer");
        Require(SUCCEEDED(render->ReleaseBuffer(frames,AUDCLNT_BUFFERFLAGS_SILENT)),"video release buffer");
        Verify(client->Start(),"video shared Start");
        Sleep(30);
    }

    void CheckClock() {
        Microsoft::WRL::ComPtr<IAudioClock> clock;
        Verify(client->GetService(IID_PPV_ARGS(&clock)), "shared clock service");
        UINT64 frequency{};
        Verify(clock->GetFrequency(&frequency), "shared frequency");
        SharedClockCheck progress;
        unsigned refills{};
        const auto start = GetTickCount64();
        ULONGLONG elapsed{};
        do {
            UINT32 padding{};
            Verify(client->GetCurrentPadding(&padding), "shared padding");
            Require(padding <= frames, "shared padding within buffer");
            if (padding < frames) {
                BYTE* data{};
                Verify(render->GetBuffer(frames - padding, &data), "shared refill");
                Verify(render->ReleaseBuffer(frames - padding, AUDCLNT_BUFFERFLAGS_SILENT), "shared submit");
                ++refills;
            }
            UINT64 position{};
            const auto hr = clock->GetPosition(&position, nullptr);
            Verify(hr, "shared position");
            elapsed = GetTickCount64() - start;
            if (hr == S_OK) progress.Observe(elapsed, position);
            if (elapsed < 1500) Sleep(10);
        } while (elapsed < 1500);
        const bool passed = progress.Passed(elapsed, frequency, refills);
        std::printf("shared mixHz=%u frequency=%llu elapsedMs=%llu playedMs=%.1f "
                    "advances=%llu maxGapMs=%llu refills=%u %s\n", mixRate, frequency, elapsed,
                    progress.PlayedMs(frequency), progress.advances, progress.LongestGapMs(elapsed),
                    refills, passed ? "PASS" : "FAIL");
        Require(passed, "shared audio must continue consuming buffers and advancing in real time");
    }
};

void CheckShared(const wchar_t* endpoint) {
    VideoClient video;
    video.Open(endpoint);
    video.CheckClock();
}

struct ReleaseLog {
    unsigned count{};
    AsioReleaseReport last{};
    static void Capture(void* context, const AsioReleaseReport& report) noexcept {
        auto& log = *static_cast<ReleaseLog*>(context);
        ++log.count;
        log.last = report;
        std::printf("ASIO rate=%u period=%u drainCalled=%d drain=0x%08lx drainMs=%llu "
                    "stopCalled=%d stop=%ld stopMs=%llu disposeCalled=%d disposeBuffers=%ld "
                    "disposeMs=%llu releaseRefs=%lu releaseMs=%llu result=0x%08lx\n",
                    report.sampleRate, report.periodFrames, report.drain.has_value(),
                    static_cast<unsigned long>(report.drain.value_or(S_FALSE)), report.drainMs,
                    report.stop.has_value(), report.stop.value_or(0), report.stopMs,
                    report.disposeBuffers.has_value(), report.disposeBuffers.value_or(0),
                    report.disposeMs, report.references.value_or(0), report.releaseMs,
                    static_cast<unsigned long>(report.result));
    }
    void Check(unsigned expected, bool drained) const {
        Require(count == expected && last.stop == asio::ASE_OK && last.disposeBuffers == asio::ASE_OK &&
                last.references.has_value() && last.result == S_OK &&
                (drained ? last.drain == S_OK : !last.drain), "ASIO teardown results");
    }
};

void RequireRendering(AudioCoreCoordinator& music, unsigned rate) {
    const auto deadline = GetTickCount64() + 3000;
    while (music.SinkState() == WasapiSinkState::Running &&
           music.Sink().Stats().submittedFrames < rate / 10 && GetTickCount64() < deadline) Sleep(5);
    const auto stats = music.Sink().Stats();
    Require(music.UsesAsio() && music.OutputFormat().sampleRate == rate &&
            music.SinkState() == WasapiSinkState::Running && stats.submittedFrames >= rate / 10 &&
            SUCCEEDED(stats.lastError), "ASIO submits silent PCM at the requested rate");
    std::printf("ASIO running rate=%u submitted=%llu\n", rate, stats.submittedFrames);
}

unsigned ParseRate(const wchar_t* text) {
    wchar_t* end{};
    const auto rate = std::wcstoul(text, &end, 10);
    Require(end != text && !*end && rate >= 8000 && rate <= 192000, "invalid sample rate");
    return rate;
}

void StartAsio(AudioCoreCoordinator& music, ReleaseLog& log, const wchar_t* clsid, unsigned rate) {
    AudioCoreCoordinatorConfig config{};
    const std::uint16_t bits = rate == 44100 ? 16 : 24;
    config.sink.format = {rate, 2, bits, bits, PcmEncoding::SignedInteger, true};
    config.sink.asioDriverClsid = clsid;
    Require(!config.sink.asioDriverClsid.empty(), "explicit ASIO CLSID required");
    config.sink.lifecycleContext = &log;
    config.sink.onAsioRelease = ReleaseLog::Capture;
    config.queueCapacity = 96;
    Verify(music.Enable(config), "enable ASIO");
    float silence[2048]{};
    for (unsigned i = 0; i < 80; ++i)
        Require(music.PushP0Interleaved(i * 1024, silence, 1024, false, false), "queue silent music");
    Verify(music.OpenEndpoint(), "open ASIO");
    Verify(music.Start(), "start ASIO");
    RequireRendering(music, rate);
}

void CheckAsio(const wchar_t* clsid, wchar_t** rates, int count, const wchar_t* endpoint) {
    ReleaseLog log;
    AudioCoreCoordinator music;
    for (int i = 0; i < count; ++i) ParseRate(rates[i]);
    // Rebuild consecutive streams in the same process, as on a seek or rate
    // change. Do not open a shared client until the final pause.
    for (int i = 0; i + 1 < count; ++i) {
        StartAsio(music, log, clsid, ParseRate(rates[i]));
        music.Disable();
        log.Check(i + 1, false);
    }
    const auto rate = ParseRate(rates[count - 1]);
    StartAsio(music, log, clsid, rate);
    Verify(music.PauseEndpoint(), "pause ASIO");
    log.Check(count, true);
    const auto retained = music.PendingSourceFrames();
    Require(music.EndpointReleased() && music.SinkState() == WasapiSinkState::Closed &&
            retained > rate / 10, "pause retains unplayed source");
    if (endpoint) {
        CheckShared(endpoint);
        Require(music.PendingSourceFrames() == retained, "shared playback preserves the queue");
        Verify(music.ResumeEndpoint(), "resume ASIO");
        RequireRendering(music, rate);
    }
    music.Disable();
    log.Check(endpoint ? count + 1 : count, !endpoint);
    std::printf("ASIO exit=%s retainedAtPause=%zu PASS\n", endpoint ? "running" : "paused", retained);
}

int wmain(int argc,wchar_t**argv) {
    const auto initialized=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    if(FAILED(initialized)) return 2;
    IMMDeviceEnumerator* enumerator{};
    if(FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(&enumerator)))) return 2;
    if(argc==2 && wcscmp(argv[1],L"--list-devices")==0) {
        IMMDeviceCollection* devices{}; enumerator->EnumAudioEndpoints(eRender,DEVICE_STATE_ACTIVE,&devices);
        UINT count{}; if(devices) devices->GetCount(&count);
        for(UINT i=0;i<count;++i) {
            IMMDevice* device{}; LPWSTR id{}; IPropertyStore* properties{}; PROPVARIANT name{};
            devices->Item(i,&device); device->GetId(&id); device->OpenPropertyStore(STGM_READ,&properties);
            if(properties) properties->GetValue(PKEY_Device_FriendlyName,&name);
            std::wprintf(L"%s | %s\n",id,name.vt==VT_LPWSTR?name.pwszVal:L"");
            PropVariantClear(&name); if(properties) properties->Release(); CoTaskMemFree(id); device->Release();
        }
        if(devices) devices->Release(); enumerator->Release(); CoUninitialize(); return 0;
    }
    enumerator->Release();
    try {
      if (argc == 3 && !wcscmp(argv[1], L"--check-handoff")) {
          const std::atomic<std::uint64_t> generation{1};
          using namespace ammod::handoff;
          const auto outcome = Run(std::wstring(L"asio:") + argv[2], Ticket{generation,1},
              [](const std::wstring& line) { std::wprintf(L"%s\n", line.c_str()); });
          Require(outcome == Outcome::Healthy || outcome == Outcome::Recovered, "ASIO shared handoff");
      } else if (argc == 3 && !wcscmp(argv[1], L"--check-shared")) {
          CheckShared(argv[2]);
      } else if (argc == 5 && !wcscmp(argv[1], L"--asio-cycle")) {
          CheckAsio(argv[2], argv + 3, 1, argv[4]);
      } else if (argc >= 4 && !wcscmp(argv[1], L"--asio-pause-exit")) {
          CheckAsio(argv[2], argv + 3, argc - 3, nullptr);
      } else if (argc != 3 || wcscmp(argv[1], L"--run-on-endpoint") != 0) {
          std::puts("Use --list-devices, --check-shared ID, --check-handoff CLSID, --asio-cycle CLSID Hz ID, "
                    "--asio-pause-exit CLSID Hz [Hz ...] or --run-on-endpoint ID. Use an idle device.");
          CoUninitialize(); return 2;
      } else for(const auto sampleRate : {48000u,44100u,96000u}) {
        AudioCoreCoordinator music;
        AudioCoreCoordinatorConfig config{};
        const std::uint16_t bits=sampleRate==48000?16:24;
        config.sink.format={sampleRate,2,bits,bits,PcmEncoding::SignedInteger,true};
        config.sink.allowResampling=sampleRate!=48000;
        config.sink.endpointId=argv[2]; config.sink.periodFrames=sampleRate/50; config.queueCapacity=96;
        Require(SUCCEEDED(music.Enable(config)),"music enable");
        float samples[2048]{};
        for(unsigned i=0;i<64;++i) Require(music.PushP0Interleaved(i*1024,samples,1024,false,false),"prebuffer");
        Require(SUCCEEDED(music.OpenEndpoint()) && SUCCEEDED(music.Start()),"initial music output");
        Sleep(30);
        for(unsigned cycle=0;cycle<3;++cycle) {
            music.PauseEndpoint();
            Require(music.EndpointReleased() && music.SinkState()==WasapiSinkState::Closed,"pause releases physical endpoint");
            Require(SUCCEEDED(music.Sink().Stats().lastError),"pause drains submitted PCM before releasing device");
            const auto retained=music.PendingSourceFrames();
            Require(retained>1920,"music queue retained");
            {
                VideoClient video; video.Open(argv[2]);
                Require(music.PendingSourceFrames()==retained,"video does not consume queued music");
                // Browsers may retain a shared stream when returning to music.
                const auto resume=music.ResumeEndpoint();
                if(SUCCEEDED(resume)) { Sleep(10); music.PauseEndpoint(); }
                else Require(music.PendingSourceFrames()==retained,"shared-client contention preserves queued music");
            }
            const auto beforeBusy=music.PendingSourceFrames();
            // Another exclusive application still owns the device on return.
            {
                WasapiExclusiveSink other;
                auto otherConfig=config.sink;
                Require(SUCCEEDED(other.Open(otherConfig)),"other player acquires released endpoint");
                Require(FAILED(music.ResumeEndpoint()),"busy endpoint is reported on resume");
                Require(music.EndpointReleased() && music.PendingSourceFrames()==beforeBusy,"busy retry retains source and releases failed client");
                other.Close();
            }
            // No fresh producer callback is supplied: retained PCM must resume.
            Require(SUCCEEDED(music.ResumeEndpoint()),"reacquire after video/exclusive application");
            Sleep(25);
            Require(music.Sink().Stats().submittedFrames>0 && music.Sink().Stats().startsBeforeFirstBuffer==0,"resume primes and submits music");
        }
        music.PauseEndpoint(); music.Disable();
        std::printf("PASS: %u Hz, %u bits; pause releases endpoint; shared video and another exclusive player; retained-queue resume (3 cycles)\n",sampleRate,bits);
      }
    } catch(const std::exception& error) {
        std::fprintf(stderr,"FAIL: %s\n",error.what()); CoUninitialize(); return 1;
    }
    CoUninitialize(); return 0;
}
