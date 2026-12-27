# Audio output tests

`output_selection` closes every handle to an isolated Windows profile and shared mapping between opens. It checks default, shared and exclusive WASAPI, ASIO, toggling the mode, and failed writes. `installer_output_selection` checks migration of earlier settings and preservation of an explicit Windows default across upgrades.

`asio_output` uses an in-memory driver in CTest. It checks channel packing, partial periods, clock and latency notifications, buffer-size changes, busy starts, and callback ordering. The `playback_lifecycle` suite also checks manual selection and the captured tail when a streaming decoder disappears before its final callback.

For a physical Windows ASIO driver, `am_exclusive_asio_tests.exe --inspect <CLSID>` reports its current clock and timing. With the device idle, `am_exclusive_asio_tests.exe --silence <CLSID> <sample-rate>` opens, submits silence, drains, releases and reacquires it twice. This can change the hardware clock. Record the initial rate and restore it after the test.

## Playback and lyric timing

`playback_clock` runs the software render buffer, wake deadlines and phase
feedback with simulated device callbacks. It exercises 44.1 through 192 kHz,
short and full startup queues, an interrupted wake, drift in both directions,
fractional quanta, reset and pause. The driver receives PCM from the existing
source path. Feedback only changes when the software client is woken.

`audio_queue_timeline` covers exact trim boundaries, partial and multiple
buffers, decoder reuse, failed starts, same-generation endpoint reopen and
concurrent clock publication. It simulates one hour each of +150 and −150 ppm
device drift, checks the WASAPI correction bounds, and verifies ASIO keeps
its own pacing. The local PCM tests distinguish a single Reset followed by
Dispose from a seek with another Reset or fresh PCM. They also reject input
that arrived across a reset. These tests use synthetic data.

For live checks, compare consecutive `audio core v2 telemetry` lines from
one active output before any pause, seek or reopen. `nativeElapsedUs` counts
consumed software frames since opening. `outputLeadUs` is output time minus
that elapsed time, after ASIO output latency or the estimated WASAPI buffer.
`pumpMs` is the requested 9, 10 or 11 ms ASIO wake interval. On WASAPI,
9 requests a 9.6 ms low-water refill. Normal 10 ms wakes follow the device
clock within ±0.2%. Do not treat a
paused record or a Windows integer media timestamp as a lyric cue. Check
for dropped frames, waits, underruns and conversion flags separately.

## ASIO to Windows shared audio

In 0.3.10 the companion coalesces release notifications and waits briefly
for immediate reopens. Only a previously active ASIO route with a unique
registered name and matching Windows render interface is eligible.
Look for `ASIO handoff` in `am-exclusive-broker.log`. A healthy shared clock
also needs successful buffer refills. Two separate streams with no progress
for about 400 ms each can trigger one short silent exclusive stream at the
stereo mix rate. The companion reports `recovered` only after another shared
stream advances. A busy device, ambiguous identity or unavailable clock
does not qualify for that recovery. A player that receives
[`AUDCLNT_E_DEVICE_INVALIDATED`](https://learn.microsoft.com/en-us/windows/win32/coreaudio/recovering-from-an-invalid-device-error)
must reopen its own stream. AMExclusive cannot replace another app's client.

`shared_handoff` supplies synthetic traces for a transient stall, frozen
clocks, invalid readings, rate changes, cancellation, failed recovery and
recovery followed by successful verification. It never opens a real device.

0.3.9 adds release failures to `asio_output` and `playback_lifecycle`.
The tests cover failed stop and buffer disposal, a missing drain callback,
partial open, direct shutdown, repeat pause and resume from retained PCM.
`asio_delayed_release` holds the mock driver until the control thread reports
each slow call. These tests and the synthetic shared-clock traces in
`regressions` use no audio hardware.

In `am-exclusive.log`, look for `ASIO release complete` or `ASIO release warning`.
The first failure is in `result`. The drain HRESULT and native ASIO `stop` and
`disposeBuffers` results are independent. Zero means success and `skipped`
means the call was unnecessary. A direct close can skip the drain.
`releaseRefs` is the return value of COM Release. It cannot tell you whether
Windows shared audio has recovered. If a wait exceeds two seconds, an
`Asio…Pending` lifecycle entry identifies the current stage. The host keeps
waiting so the driver thread cannot access freed memory.

The following **manual hardware probe** sends only silence. It can temporarily
interrupt other playback and change the DAC clock. Match the ASIO CLSID and
Windows render endpoint to the same physical device. Record the initial ASIO
rate with `--inspect` and use that rate for the final stream.

```powershell
cmake --build mod/build --config Release --target am_exclusive_endpoint_lease_probe am_exclusive_asio_tests
$probe = '.\mod\build\Release\am_exclusive_endpoint_lease_probe.exe'
& $probe --list-devices
# Set $endpoint to the render ID and $driver to the ASIO CLSID including braces.
& '.\mod\build\Release\am_exclusive_asio_tests.exe' --inspect $driver
# Set $initialRate to the reported currentRate and $otherRate to another supported rate.
& $probe --check-shared $endpoint
& $probe --asio-cycle $driver $initialRate $endpoint
& $probe --check-shared $endpoint
& $probe --asio-pause-exit $driver $otherRate $initialRate $initialRate
& $probe --check-handoff $driver
& $probe --check-shared $endpoint
```

Check each exit code. `--check-handoff` runs the companion's live detection
and conditional silent recovery on a uniquely matched device. Run it only
after releasing ASIO. `--asio-cycle` pauses, tests shared audio, resumes from
the retained queue and shuts down during playback. `--asio-pause-exit` rebuilds
the listed streams in order, pauses the last one and exits. Each subsequent
`--check-shared` starts a new process on that exact endpoint. It keeps refilling a
silent shared stream for 1.5 seconds and compares the
[device position and clock frequency](https://learn.microsoft.com/en-us/windows/win32/api/audioclient/nf-audioclient-iaudioclock-getposition)
with elapsed time. Acceptance requires at least ten advances and five refills,
no backward steps, gaps of at most 300 ms, and elapsed audio within 20% of
wall time. A successful Start or a single advance cannot pass. This verifies
the Windows render path. It does not test audible output or automatically
reset hardware.

## Fork regression checks

`apple_compatibility` calls the production WinRT getter against a synthetic
COM object. It verifies rejection of unknown IIDs, invalid slots and missing
metadata. On machines with the .NET Framework C# compiler, `playback_metadata`
builds independent ECMA-335 fixtures with reordered getters, an incorrect
integer width, a wrong Boolean type, a missing property and a bad signature.
For a read-only check of the installed Apple Music metadata, run

```powershell
$package = Get-AppxPackage -Name AppleInc.AppleMusicWin
& .\mod\build\Release\am_exclusive_apple_tests.exe $package.InstallLocation
```

`lossless_filter` exercises the production pre-filter, leaf and post-filter
callbacks using synthetic alternatives and token accessors. It checks both
quality tiers, all three rate limits, AAC-only input, policy changes,
per-thread evaluation and rejection of a bandwidth downgrade.

`playback_lifecycle` replays first Play with the timing order observed on
Apple Music 1.7.3. The parent starts before the ALAC decoder is registered,
and the child receives no second initialization. The test verifies the first
stereo samples at 44.1 kHz (16 and 24 bit) and 48 kHz (24 bit). It also
covers pause, cancellation, unrelated starts, ambiguous decoders and handle
reuse. No test starts Apple Music or controls a physical device.

0.3.7 extends `playback_lifecycle` with five 44.1 kHz initializations reconstructed
from playback logs. A cached 24-bit hint competes with four 16-bit decoders and
one 24-bit decoder in separate runs. Each run checks the live source format and
the first stereo samples at an in-memory endpoint. Further cases cover the
reverse bit-depth change, a still-registered 48 kHz predecessor during a natural
handoff and a seek with transient decoders. Ambiguous candidates, stale cookies,
descriptor refreshes and unrelated units must not authorize a new binding.
The tests use synthetic PCM and never start Apple Music or acquire hardware.

0.3.3 reproduces a successor AudioUnit initialization prematurely retiring the
current decoder, then verifies the production-runtime protection. Coverage
includes early child/parent Starts, same-unit reuse, 96-to-48 kHz handoff,
bounded prefetch backpressure without blocking current PCM, complete staged
PCM promotion after old-unit teardown, canceled/reused registrations, late
source precision, both Next event orderings, manual selection of a different
song, explicit pause/resume and seek cancellation. These tests never start a
runtime worker or acquire an audio device; actual Apple Music/optical playback
is still a post-install acceptance check.

0.3.1 adds a hardware-free playback lifecycle test linked against the production
runtime. It checks unexpired/paused drains, bounded EOF recovery, same-decoder
rearming, retired pointer reuse, a 96-to-48 kHz successor, and selection/play
pause fences. Mock media transport tests check confirmed round trips, same-title
different-artist identities, paused requests, first-item fallback and unavailable
single-item queues. These tests acquire no audio endpoint and do not control
the user's Apple Music session. Settings replay and actual natural transitions
still require post-install Apple Music/device acceptance testing.

The reopen helper runs only after the elected Agent applies changed settings.
It coalesces requests, waits through user pauses and cancels an old item when
the user changes tracks. Reopen uses a verified previous/next (or next/previous)
round trip, starts the song from the beginning, and is best-effort when Apple
disables queue navigation. It records confirmation/failure in
`am-exclusive-recovery.log`; API acceptance alone is never reported as success.

0.3.0 also checks the default 96 kHz ceiling, 96/88.2 preservation, fallback
to Apple's 48 kHz candidate, no over-limit admission, and explicit 192 kHz.
`am_exclusive_source_selection_probe` is an explicit test DLL excluded from
normal builds and installers. In a standalone replay host, it uses the
named subtype filter and selection boss to identify lossless candidates,
then applies the same rate-selection policy. It does not patch a running
player or read private object layouts.

`ctest --test-dir <build-directory> -C Release --output-on-failure` runs the
Agent election/quality/callback tests and the PowerShell installer SID tests.
They do not acquire audio endpoints or modify scheduled tasks.

Build `am_exclusive_endpoint_lease_probe` explicitly. Use `--list-devices`, then
`--run-on-endpoint <endpoint-ID>` on an idle endpoint. It sends silence and
checks pause/release, a real shared video-style client (including a still-open
client on music resume), another exclusive owner, retry without consuming
queued music, and resume without a fresh producer block. The 48 kHz/16-bit,
44.1 kHz/24-bit and 96 kHz/24-bit source cases each run three cycles. This was
verified on an NVIDIA display-audio endpoint; TOPPING and Apple Music UI
integration require separate device/application validation.

`am_exclusive_quality_probe` is an explicit test DLL, excluded from normal
builds and installer payloads. `RunQualityAbiProbe` requires an already loaded
CoreMedia/CoreFoundation in an isolated test process. It temporarily
installs the quality hooks, runs the behavioral self-test, constructs a
strict ALAC leaf and tree through named exports and removes the hooks.
The self-test covers normal and fallback branches, AAC-only input and
switching among 48, 96 and 192 kHz caps. The probe rejects a previously
hooked factory. These checks do not verify streaming or audible output.

## Existing drain probe

Build explicitly (the target is excluded from normal builds):

```powershell
cmake --build <build-directory> --config Release --target am_exclusive_drain_probe
<build-directory>\Release\am_exclusive_drain_probe.exe --run-on-default-device
```

This acquires the current default render endpoint in exclusive mode and sends
only silence. Stop other playback first. The device must support stereo packed
24-bit and 16-bit PCM at 192, 96 and 44.1 kHz. Unsupported formats are reported
as failures, not skipped. It is deliberately not registered as an unattended
CTest.

The 36 cases cover empty, partial and full terminal packets, source starvation,
pause/resume during drain, initially empty sources, and producer notifications
as well as polling. The source rejects any request after its terminal packet.
Each case requires clock-certified completion without underruns or errors.

Motivation: on a C-Media-based USB endpoint (Fosi Audio DA2120C), end-of-stream
drains that followed a source starvation wait timed out intermittently (3-4 of
the 36 cases per run, always `wait=1` cases). The device loses its event/clock
cycle when a packet is released into a stopped, previously run exclusive
stream: IAudioClock parks below the committed end-of-stream position and the
drain can only fault. Restarting the preserved endpoint queue before releasing
the next packet (with a readiness check first, so the restarted stream is
filled on the same wake) made all 36 cases pass repeatedly on the same
hardware.

These are transport/control tests. They do not establish audible correctness
or Apple Music lifecycle behavior.
