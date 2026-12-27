<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/ame-logo-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="assets/ame-logo.svg">
    <img src="assets/ame-logo.svg" alt="AME." width="480">
  </picture>
</p>

# AMExclusive

**0.3.11 integrates [upstream 1.93](https://github.com/AntiOblivionis/AMExclusive/releases/tag/1.93).** AudioQueue now identifies the active decoder and supplies the exact leading and trailing trims for gapless playback. WASAPI exclusive follows the device clock. ASIO retains latency-aware pacing and shared-output recovery. Both paths retain queued music when paused. Local PCM distinguishes seeks from end of track using decoder events. The source limits remain 48, 96 and 192 kHz.

AMExclusive reads playback interfaces from the installed Apple Music WinMD metadata and tests the behavior of CoreMedia exports before enabling lossless selection. Upgrading preserves the selected device, output mode and conversion settings. ASIO clock correction changes when the player supplies audio and leaves PCM sample values intact.

**0.3.10 keeps the playback clock aligned with audio.** Large decoder bursts at the start of a track could leave the player clock behind the music. AMExclusive now compares consumed software frames with output progress, accounts for ASIO latency and keeps timer delays from accumulating. Clock correction leaves PCM values, source selection and the device sample rate alone. Apple Music's lyric timestamps and Windows media updates can still vary.

**Windows audio after ASIO.** After release, the companion checks the uniquely matching Windows output with silence. If two separate shared streams both have a frozen clock and consume no buffers, it tries one brief silent WASAPI exclusive stream at the existing stereo mix rate and checks again. It skips ambiguous devices and cancels pending checks when playback resumes. See [diagnostics and hardware tests](mod/tests/README.md#asio-to-windows-shared-audio). Upgrades retain output and conversion preferences.

**0.3.9 checks ASIO shutdown on pause and exit.** AMExclusive records drain, driver stop and buffer disposal results in `am-exclusive.log`. A failed release now shows a warning on pause and keeps the queued music for resume. If the driver takes more than two seconds to return, the log identifies the pending operation. An [optional, silence-only check](mod/tests/README.md#asio-to-windows-shared-audio) measures Windows shared playback after ASIO exits. It runs separately from the player and never resets the device. Upgrades keep the saved output device, mode, conversion setting and source rate limit.

**0.3.8 restores player status and lossless source selection on Apple Music 1.7.3.** It also fixes a first-play failure where the timeline advanced in silence until you switched tracks. AMExclusive now remembers the output start while it waits for the matching lossless decoder. The update keeps your saved output mode and device, ASIO and WASAPI support, pause and resume behavior, and the 48 / 96 / 192 kHz source limits.

**0.3.7 fixes a cause of silence after a track change or seek.** An old 24-bit hint could prevent a 16-bit track at the same sample rate from starting. AMExclusive now checks the live lossless decoder, preserves the next song while the previous one finishes and identifies the new decoder when Apple Music rebuilds playback after a seek. This release keeps ASIO, saved output choices, pause and resume behavior, and the default 96 kHz source limit.

**0.3.6 remembers your output device.** The output menu restores Windows default, a specific shared or exclusive WASAPI endpoint, or your ASIO driver when Apple Music reopens. The upgrade carries over an existing ASIO selection. An unavailable WASAPI endpoint stays selected while playback temporarily uses the Windows default. Exclusive output opens when music plays.

**0.3.5 fixes silence after a natural track change.** Apple Music can start the next song's hardware output while AMExclusive is still draining the previous song. The player now retains that start through the handoff, including when the two songs use different sample rates.

**0.3.4 adds ASIO output, manual track selection and a streaming tail fix.** Choose the installed x64 driver under **Output device → [ASIO]**. Each song opens the driver at the selected Apple source rate. The driver supplies the channel format, preferred buffer size and output latency each time it opens. Pause frees the driver for other apps. A driver reset or buffer-size change during playback triggers renegotiation. The default Apple lossless source ceiling is 96 kHz. Local rate conversion remains opt-in.

Row Play, double-click and a queue-item change after a single click identify manual selection. A natural streaming stop followed by early decoder disposal drains already captured PCM through the output before handing off to the next song.

**0.3.3 — Protect the playing song from next-track predecode.** A successor's early AudioUnit initialization or Start now keeps the current decoder, output identity and PCM queue intact. Its bounded PCM reservoir is promoted after natural retirement; explicit selection requires the selected graph's initialization/Start instead of assuming the prefetched song is the target. Canceled or replaced decoder registrations are discarded. Inspired by Orion's active-graph deferral, adapted to this fork's pause/release and transport fences. Hardware-free production-runtime regressions cover natural handoff, parent-only Start, sample-rate changes, prefetch backpressure, cancellation, late source precision, pause, seek and both Next event orderings. Actual Apple Music/device playback remains a post-install acceptance check.

**0.3.2 — Restore player-state observation on Apple Music 1.7.** Ports upstream 1.8's modern/legacy IPlayer and INowPlayingItem probing. The previous observer failed with E_NOINTERFACE, leaving stale pause intent that could prevent a newly bound song from activating. Modern observer attachment verified on package 1.1792.39942.0. The 96 kHz source policy remains intact; other upstream 1.8 changes are not included.

**0.3.1 — Playback lifecycle recovery and automatic settings replay.** Reused Apple decoders rearm after natural EOF, paused selections discard stale resume work, and drain waits are bounded by queued-audio duration plus a three-second margin (user pauses do not consume the deadline). Settings replay is coalesced and preserves pauses. It restarts from the beginning using verified queue navigation; queues that cannot navigate, including some single-item queues, may require manually reopening the song. See the recovery log for confirmation.

**0.3.0 — Apple lossless source sample-rate limit.** The output-device flyout now offers 48 / 96 / 192 kHz source limits, defaulting to 96 kHz. Keep Apple's native setting on Hi-Res Lossless. On reopening a song, select the highest existing Apple ALAC/QLAC version within the limit: 96+48 selects 96; 176.4/192+48 selects 48; 88.2 is preferred over 48 when available. This selects a source before decoding and does not resample audio locally. The setting persists across upgrades. Since 0.3.1, changed source/output/buffer/conversion settings automatically request a current-track reopen after application; a paused song waits for user resume. AAC-only titles retain native behavior; over-limit lossless sources are rejected when no compliant lossless version exists. See [Chinese instructions](README.zh-CN.md) and [validation](mod/tests/README.md).

This fork merges [lucap9056's output device selector](https://github.com/lucap9056/AMExclusive/tree/output-device-selector). Pausing drains the short committed device buffer and releases exclusive ownership; resuming reacquires the selected/default endpoint while retaining queued music. A busy device is reported and retried automatically. Agent ownership is stable across reconnects, CoreMedia quality locking verifies the filter behavior at runtime, and installer identity checks use the persisted task XML SID instead of resolving display names. See [regression tests](mod/tests/README.md) for validation and limits.

### Make Apple Music on Windows a “Pro” Hi-Fi Player

[中文](README.zh-CN.md)

[Website](https://amexclusive.tgwgroup.ltd/en/) · [Documentation](https://amexclusive.tgwgroup.ltd/en/docs/)

## Description

AMExclusive (AME) is an open-source project designed specifically for Apple Music on Windows. It adds WASAPI exclusive audio output and forces Apple Music to use the highest available audio quality, with the goal of turning Apple Music into a more capable Hi-Fi player that can achieve bit-perfect output on supported hardware and configurations.

## Development and Test Environment

- Windows 11 x64
- Apple Music 1.7.3.59 (x64 package `1.1795.15106.0`) for the metadata and filter checks. Earlier releases were tested with `1.6.4.90`, `1.7.0.155` and `1.7.3.57`.

Playback observation resolves the installed WinMD interfaces and verifies the signatures of six getters. Lossless selection uses named CoreMedia exports and checks their behavior on synthetic alternatives before enabling the filter. If the required contracts change, the affected feature stays disabled. The checks do not establish compatibility with every future Apple Music build.

## Features

1. **WASAPI exclusive output**  
   Sends audio directly to the selected Windows output device in exclusive mode, avoiding the normal shared-mode Windows audio mixing path.

2. **Forced highest audio quality**  
   Removes Apple Music's native low-bandwidth quality downgrade behavior and keeps waiting for the highest available lossless stream instead of automatically falling back to a lower audio specification.

3. **Bit-perfect output**  
   Preserves the source sample format through the supported playback path and submits integer PCM directly to WASAPI, allowing bit-perfect playback when the source, device, and supported output format match.

4. **Optional sample-rate and bit-depth conversion for device compatibility**

   The optional compatibility switch first tries lossless output at the original rate, then permits up/downsampling, bit-depth conversion and float32 output while retaining WASAPI exclusive output and the existing quality lock. For example, both 44.1 kHz/24-bit and 96 kHz/24-bit sources can use a 48 kHz/16-bit-only endpoint. Each output format must pass the driver's exclusive support check and initialization; shared-mode output is never a fallback. The probe includes common integer containers, float32, alternate WAVEFORMATEX/EXTENSIBLE declarations and the device's mix rate as a candidate only.

   Among rates at or above 44.1 kHz (or the source rate if lower), source precision is preferred, then float32/24-bit, then 16-bit. Within each precision group, try the original rate, the nearest higher rates, then descending lower rates. Lower-bandwidth outputs are the last resort. Upsampling uses a band-limited interpolation filter to suppress spectral images; downsampling suppresses aliasing. Depth reduction uses TPDF dither and saturating rounding. Compatibility mode also accepts local int32 audio through Apple's decoded float32 stream without claiming original int32 bit-perfect recovery. Converted output is labelled explicitly. With the switch off, the existing lossless format policy and PCM path are unchanged.

## Recommended Settings

In Apple Music, open **Settings > Playback** and use the following settings:

- Turn **Crossfade** off.
- Turn **Sound Enhancer** off.
- Turn **Sound Check** off.
- Turn **Lossless Audio** on.
- Set both audio-quality selectors below Lossless Audio to **Hi-Res Lossless (ALAC)**.
- Turn **Dolby Atmos** off.
- Turn **Exclusive Mode** on.
- Enter an integer from `1` through `100` milliseconds in **Hardware buffer** field and select **Apply**. The setting is used when exclusive output opens for the next song. The default is `20` ms; try a higher value if encountering playback problems.
- Enable **Allow compatible format conversion for unsupported formats** if your device cannot play the original format. The setting applies when the next song opens.
- Turn **Spatial sound** off.

With a separate DAC and amplifier, keep the Apple Music app volume, Windows output volume, and DAC output volume at maximum, and adjust listening volume only on the amplifier. With an integrated DAC/amp, keep the Apple Music app volume and Windows output volume at maximum, and adjust listening volume using the DAC/amp hardware control. Before applying these settings for the first time, lower the amplifier or DAC/amp hardware volume to avoid an unexpectedly high sound level.

## Build and Install

### Build with GitHub Actions

1. Open [Actions → Build Setup](https://github.com/AntiOblivionis/AMExclusive/actions/workflows/build-setup.yml). To build your own changes, fork the repository and enable Actions in your fork first.
2. Select **Run workflow**, choose the branch, and run it.
3. When the run succeeds, download **AMExclusive-Setup-x64** from **Artifacts** and unzip it to obtain `AMExclusive-Setup.exe`.

The workflow runs only when manually triggered. It builds Windows x64 Release and checks the embedded installer payload; it does not publish a GitHub Release. No Apple Music installation is needed on the runner: it downloads pinned Microsoft Windows App SDK / WinUI metadata packages from NuGet and verifies `Microsoft.UI.Xaml.winmd` against a pinned SHA-256 before building. Apple Music is still required on the PC where you install AMExclusive. Artifacts are retained for 14 days; downloading them requires signing in to GitHub.

### Build locally

To build from source, install Visual Studio 2022 or newer MSVC Build Tools, a Windows 11 SDK, CMake 3.24 or newer, and PowerShell. By default, the build script reads the required WinUI metadata from the locally installed Apple Music package:

```powershell
cd mod
.\scripts\Build-Mod.ps1 -Configuration Release
```

Apple Music does not need to be installed on the build machine if you provide standalone metadata instead:

```powershell
cd mod
.\scripts\Get-WinUIMetadata.ps1 -OutputDirectory .\build\winui-metadata
.\scripts\Build-Mod.ps1 -Configuration Release -WinUIMetadataDirectory .\build\winui-metadata
```

The installer will be generated at:

```text
mod\build\dist\AMExclusive-Setup.exe
```

To install or upgrade, run `AMExclusive-Setup.exe` and choose `1`. Then open Apple Music, go to **Settings > Playback**, and enable **Exclusive mode**.

To uninstall, run the same setup and choose `2`, or uninstall **AMExclusive** from **Windows Settings > Apps > Installed apps**.

## Acknowledgements

Thanks to the [LINUX DO community](https://linux.do/) for the discussion, support, and feedback provided during the development and testing of this project.

This project uses the following open-source projects:

- [MinHook](https://github.com/TsudaKageyu/minhook) — provides the Windows x64/x86 API hooking foundation.
- [rigtorp/SPSCQueue](https://github.com/rigtorp/SPSCQueue) — provides the bounded single-producer, single-consumer queue used on the real-time audio path.

Thanks to these projects and their contributors. Complete version, copyright, and license information is available in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## License and Disclaimer

Project-authored source code is released under the [MIT License](LICENSE). Third-party components retain their respective upstream licenses; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

AMExclusive is an independent and unofficial open-source project. It is not affiliated with, endorsed by, or licensed by Apple Inc. Apple Music is a trademark of Apple Inc.

This project is not guaranteed to operate correctly across different software, hardware, driver, or audio-device configurations. Its use may cause unforeseen consequences, and users assume the associated risks.

This project does not distribute Apple software, Apple binaries, decrypted media, or DRM-free reference files, and it does not provide functionality intended to bypass DRM protection.
