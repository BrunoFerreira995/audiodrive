# Audio32 Driver for macOS

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
![Audio32 0.2.0](https://img.shields.io/badge/Audio32-0.2.0-blue)
![C++20](https://img.shields.io/badge/C%2B%2B-20-blue)
![CMake](https://img.shields.io/badge/build-CMake-informational)
![macOS](https://img.shields.io/badge/platform-macOS-lightgrey)
![Apple Silicon](https://img.shields.io/badge/Apple%20Silicon-ready-lightgrey)

Audio32 is a C++20 static library for Float32 playback, capture and DSP. On macOS,
it runs inside your application and uses CoreAudio for device access.

[Build and install](#macos-quick-start) · [Verify the installation](#verify-the-installation) · [Buffer ownership](docs/design.md#buffer-ownership-and-transitions)

## What's new in 0.2.0

- Playback, recording, loopback and input capture transfer complete frames even when
  a ring wraps or its capacity is not divisible by the channel count.
- Recording and loopback can be drained or disabled during playback. Each has a
  separate dropped-sample counter. The render callback never waits for a drain.
- Changing channels or sample rate discards incompatible queued data. Changing
  just the playback period preserves samples still in the ring.
- AudioQueue startup rejects undersized buffers and reports enqueue failures
  through `lastBackendError()`. A subsequent `start()` can retry.

**Upgrading from 0.1.x:** rebuild and relink applications with the new headers
and both static libraries from the same installation. The driver and capture
classes have changed layout.

## Design Goals

- Real-time-safe audio callback design
- Float32-first processing pipeline
- Minimal external dependencies
- Modern C++20 API surface
- Backend abstraction for future platform support
- Lock-free single-producer / single-consumer buffer movement
- SIMD optimization for hot DSP paths

## Current Features

- 32-bit floating-point audio pipeline
- Configurable internal audio processing buffer
- Selectable playback periods from 32 to 2048 frames
- Low-latency-oriented architecture
- Multi-channel support up to 32 channels
- CoreAudio `AudioQueue` output backend
- Single-producer / single-consumer (SPSC) rings with frame-aligned I/O
- Standalone ARM NEON gain/limiter helper with scalar fallback
- Modular architecture
- CMake build, example program, and tests

## Experimental Surfaces

- MIDI control-change mapping for DSP parameters
- AudioUnit packaging metadata
- AVFoundation, Metal, Bluetooth, and spatial audio capability boundaries
- In-memory rendered-output recording and loopback capture

## Supported Platforms

| Platform | Backend | Status |
|----------|---------|--------|
| macOS 14+ | AudioQueue (default output), native AudioUnit | Library tested locally on Apple Silicon |
| Linux | ALSA via miniaudio | Device validation pending |
| Windows | WASAPI via miniaudio | Device ID conversion blocks the MinGW build |

## Architecture

```text
Application -> optional Mixer -> AudioDriver::write() -> playback ring
                                                              |
                                                      render callback
                                                              |
                                                       DspEngine::process()
                                                              |
                                +-----------------------------+-----------------+
                                v                             v                 v
                          device output                recording ring     loopback ring

Physical input -> AudioInputCapture -> input ring -> application
```

## Internal Buffer

`AudioDriver(bufferBytes)` preallocates three independent rings: playback,
recording and loopback. The capacity in bytes applies to **each** ring and is
independent of the render period.

Default configuration:

| Parameter | Value |
|-----------|-------|
| Ring capacity | 1 MiB (262,144 Float32 samples) per ring |
| Sample Format | Float32 |
| Channels | 2 interleaved (configurable from 1 to 32) |
| Sample Rate | 48 kHz (configurable from 8 to 384 kHz) |
| Playback period | 128 frames |

## Playback Buffer Sizes

The seven presets specify the requested application block size. The device can
use a different hardware period. The table shows one block at 48 kHz.

| Buffer | Period at 48 kHz | Typical application |
|--------|------------------|---------------------|
| 32 frames | 0.667 ms | Highly responsive DSP |
| 64 frames | 1.333 ms | Virtual instruments |
| 128 frames | 2.667 ms | Production and monitoring |
| 256 frames | 5.333 ms | Recording and mixing |
| 512 frames | 10.667 ms | Stable playback |
| 1024 frames | 21.333 ms | Latency-insensitive processing |
| 2048 frames | 42.667 ms | Large-buffer operations |

The table's period describes the callback interval only. Total hardware latency also
includes the queue depth, device buffers, DAC/ADC, and the operating system.

```cpp
driver.setBufferSize(audio32::BufferSize::Frames128);
// or use an arbitrary period accepted by the backend:
driver.setPeriodFrames(256);
```

## Audio Formats

Current support:

- Interleaved `Float32` samples for the main driver API
- PCM 16-bit, 24-bit, and 32-bit conversion to `Float32`
- Float64 conversion to `Float32`
- LPCM WAV decoding to interleaved `Float32`
- MP3 and FLAC decoding via pinned miniaudio

AIFF and CAF readers are experimental: AIFF sample-rate conversion and CAF
byte order have known correctness issues.

Planned:

- Native non-`Float32` processing paths
- AAC and Ogg decoding
- More complete metadata and channel-layout handling

## DSP Features

Current:

- Built-in Neutral, Voice, Room, and Echo presets with versioned effect-chain serialization
- Gain control
- Hard output ceiling applied per sample
- Stereo mixing
- Channel routing
- Offline magnitude spectrum via direct DFT
- Three-band biquad EQ with low/high shelves and a parametric mid band
- Stereo-linked soft-knee peak compressor with attack and release
- Damped comb/all-pass reverb with independent channel tails
- Fractional delay with feedback and smoothed delay-time changes

Planned:

- Additional filter types and compressor detector modes
- Additional effect presets
- Broader spectrum analysis tools

See [DSP configuration and processing contract](docs/dsp.md) for parameter ranges, lifecycle, and validation limits.

## Thread Safety

| Component | Status |
|-----------|--------|
| `AudioBuffer` | One producer writes; one consumer reads and may discard published samples with `clear()` |
| `AudioDriver` | Serialize lifecycle and format changes on one control thread. One producer may call `write()` concurrently. |
| `DspEngine` | Configure with exclusive access; `process()` runs on the render thread |
| `CoreAudioBackend` | Owns backend lifecycle state and render callback handoff |

`write()` returns a count of **samples**. In stereo, a successful write of
128 frames returns 256. Handle short writes and coordinate the producer's source
format with the control thread. `AudioBuffer::readInterleaved()` fills any
unused part of the destination with silence.

Recording and loopback can be toggled and drained during playback from non-real-time
threads. Disabling a capture discards its unread samples; drain first to keep them.
`recordingDroppedSamples()` and `loopbackDroppedSamples()` count samples lost
to overflow. A new session or a format change resets the corresponding count.

## Performance Targets

- Target latency: below 5 ms
- Target behavior: no audio dropouts under normal load
- Lock-free audio-buffer movement
- Real-time-friendly render callback
- High throughput on Apple Silicon

Repeatable DSP processing benchmarks, raw CSV results, and machine/compiler metadata
are published in [the benchmark report](docs/benchmarks.md). The benchmark measures
processing duration against the audio buffer period; it does not measure end-to-end
hardware playback latency.

At 48 kHz stereo with all effects enabled, the recorded Apple M4 run measured
6.625 µs p99 for 128 frames (2,666.67 µs buffer period). Results depend on hardware,
scheduler load, compiler, and build configuration.

## macOS Quick Start

Requirements: macOS 14+, a C++20 compiler and CMake 3.25+. Install the Xcode
Command Line Tools and CMake if needed:

```bash
xcode-select --install
brew install cmake
```

From the repository root, build and test the Release configuration:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

If you moved the checkout, add `--fresh` to the configure command. The default
macOS build runs seven CTest suites, including concurrent capture transitions
and AudioQueue error recovery with a simulated queue. For sanitizer builds,
see [local sanitizer and stress tests](docs/benchmarks.md#local-sanitizers-and-stress).

Install or upgrade for the current user:

```bash
cmake --install build --prefix "$HOME/.local"
```

For a system-wide installation, use `/usr/local` instead:

```bash
sudo cmake --install build --prefix /usr/local
```

The install target provides `include/audio32/*.hpp`, `lib/libaudio32.a` and
`lib/libaudio32_miniaudio.a` under the chosen prefix. The standalone example,
diagnostic tools and optional JUCE plugin are separate build targets.

## Verify the installation

Save this as `audio32_check.cpp`. It checks the installed version and a
three-channel write without opening a device. A ring with seven sample slots
can accept two complete frames.

```cpp
#include <audio32/audio_driver.hpp>
#include <audio32/version.hpp>

#include <array>
#include <iostream>

int main() {
    audio32::AudioDriver driver(7 * sizeof(float));
    driver.setChannels(3);
    const std::array<float, 9> samples{};
    const auto written = driver.write(samples);
    std::cout << "Audio32 " << audio32::version << ": " << written << " samples\n";
    return written == 6 && driver.recordingDroppedSamples() == 0 ? 0 : 1;
}
```

Set `prefix` to the installation you want to test:

```bash
prefix="$HOME/.local"
c++ -std=c++20 -I"$prefix/include" audio32_check.cpp \
    "$prefix/lib/libaudio32.a" "$prefix/lib/libaudio32_miniaudio.a" \
    -framework AudioToolbox -framework AVFoundation -framework CoreAudio \
    -framework CoreFoundation -framework Metal -o audio32_check
./audio32_check
```

Expected output: `Audio32 0.2.0: 6 samples`. For device playback, see
[`examples/basic_playback.cpp`](examples/basic_playback.cpp) and run
`./build/audio32_example` from the repository root.

## API Overview

Primary `AudioDriver` methods:

- `initialize()`
- `start()`
- `stop()`
- `setSampleRate()`
- `setChannels()`
- `setBufferSize()`
- `setPeriodFrames()`
- `periodFrames()`
- `setOutputBackend()`
- `setOutputDeviceUid()`
- `write()`
- `starvationCount()`
- `underrunCount()`
- `lastBackendError()`
- `dsp()`
- `mixer()`
- `setRecordingEnabled()`
- `takeRecordedSamples()`
- `recordingDroppedSamples()`
- `setLoopbackCaptureEnabled()`
- `takeLoopbackSamples()`
- `loopbackDroppedSamples()`

Supporting modules:

- `audio_io`: PCM conversion and LPCM container decoding
- `DspEngine`: gain, limiter, analysis, and stateful effects
- `Mixer`: channel routing and mono/stereo expansion
- `MidiMapper`: MIDI CC mapping for DSP parameters
- `CoreAudioBackend`: macOS playback backend boundary

## Project Structure

```text
Audio32/
+-- include/   Public headers
+-- src/       Library implementation
+-- examples/  Basic playback example
+-- tests/     CTest suites and audio fixtures
+-- plugins/   Optional JUCE AU/VST3 targets
+-- tools/     Hardware diagnostics and offline rendering
+-- docs/      Design notes
`-- build/     Generated local build output
```

## Current Limitations

- `starvationCount()` tracks short playback reads. `underrunCount()` tracks invalid or undersized AudioQueue buffers. Neither measures device-level dropouts.
- The optional AU/VST3 plugin currently fails to compile against JUCE 8.0.12. The default library build does not require JUCE.
- `AudioDriver` recording/loopback remain rendered-output capture; `AudioInputCapture` provides physical device input.
- Metal, Bluetooth, and spatial audio support are capability/reporting boundaries, not full user-facing workflows.

## Roadmap

Checked items represent implemented library features or published repository artifacts.
Hardware validation and broader integrations remain separate milestones.

### Phase 1: Core Library

- [x] Public `AudioDriver` facade
- [x] Fixed-size circular audio buffer
- [x] Mixer with channel routing
- [x] DSP pipeline with gain, limiter, and analysis hooks
- [x] CoreAudio backend boundary
- [x] CMake build, example app, and tests

### Phase 2: macOS Playback Backend

- [x] Wire the CoreAudio render callback to an AudioQueue output path
- [x] Add output device UID selection and Float32 stream configuration
- [x] Handle stop/start recovery and backend error reporting
- [x] Add manual validation through the playback example

### Phase 3: Format and I/O Support

- [x] Add integer PCM to `Float32` conversion
- [x] Add WAV LPCM decoding
- [ ] Correct AIFF sample rates and CAF byte order and add reference tests
- [x] Add rendered-output recording capture
- [x] Add output loopback capture

### Phase 4: Pro Audio Features

- [x] Add DSP framework for effects
- [x] Add AudioUnit packaging metadata
- [x] Add MIDI control mapping API
- [x] Add AVFoundation integration boundary
- [x] Production-grade equalizer DSP implementation (see [DSP contract](docs/dsp.md))
- [x] Production-grade compressor DSP implementation (see [DSP contract](docs/dsp.md))
- [x] Production-grade reverb DSP implementation (see [DSP contract](docs/dsp.md))
- [x] Production-grade delay DSP implementation (see [DSP contract](docs/dsp.md))

### Phase 5: Performance and Platform Polish

- [x] Add ARM64 and Apple Silicon DSP capability detection
- [x] Add standalone SIMD gain/limiter helper
- [x] Add Metal visualization data preparation
- [x] Add Bluetooth and spatial audio capability reporting boundaries
- [x] Publish [repeatable DSP processing latency benchmarks and baseline results](docs/benchmarks.md)
- [x] Add ASan/UBSan and ThreadSanitizer workflows
- [x] Add concurrent SPSC buffer and randomized DSP stress tests
- [x] Add a manual benchmark workflow with CSV and machine metadata artifacts

### Phase 6: Deployment Validation and Expanded Audio Support

See [implementation details and deployment evidence](docs/phase6.md).

- [ ] Run sanitizer and stress workflows on hosted macOS and Linux runners — [attempt blocked by GitHub account billing](https://github.com/BrunoFerreira995/audiodrive/actions/runs/37054644906)
- [ ] Publish hardware playback and physical round-trip latency measurements
- [ ] Validate effect sound quality through listening tests
- [x] Add effect presets and versioned effect-chain serialization
- [x] Implement a native CoreAudio AudioUnit render backend
- [x] Add hardware input capture API
- [ ] Restore the AudioUnit effect plugin build and host test with JUCE 8.0.12
- [x] Add MP3 and FLAC compressed audio decoding
- [x] Add ALSA and WASAPI native backend implementations
- [ ] Validate native devices on Linux and Windows
- [x] Record sustained hardware playback under CPU load with buffer starvation and callback timing counters
- [ ] Measure device-level underruns under sustained load
- [ ] Validate plugin in DAWs and with auval; sign/notarize release artifacts

### Phase 7: AudioUnit Plugin UX and Compatibility

- [x] Add factory presets (Neutral, Voice, Room, Echo) to the AU plugin program list
- [x] Add parameter units (dB, Hz, ms, s, %) and improved display formatting
- [ ] Finish the custom JUCE editor and connect live meters
- [x] Add global bypass parameter with proper host automation
- [x] Integrate MIDI CC mapping via `MidiMapper` for the plugin (CC learn/assignment UI)
- [ ] Report plugin latency using the JUCE `setLatencySamples()` API
- [x] Support loading/saving `.chain` preset files from the plugin UI
- [ ] Validate AU parameter changes, mono/stereo, block sizes and state round-trip
- [x] Add VST3 format support alongside AU
- [x] Add `auval` and code signing/notarization scripts/workflows
- [x] Optimize parameter change detection to avoid redundant DSP updates

### Phase 8: Real-time Safety, CI Hardening & Hardware Validation

- [x] Add a static audit for selected allocation and locking patterns
- [x] Harden native_audio.cpp: null buffer checks, overflow protection, error propagation
- [ ] Fix WASAPI ID conversion and validate stable device IDs on Linux and Windows
- [x] Add strict CI gates (fail on sanitizer warnings) and RT audit in workflows
- [ ] Unblock and fix hosted sanitizers/TSAN on all runners
- [ ] Measure physical round-trip latency with loopback
- [ ] Measure device underruns/xruns under sustained load

## Research

- Dolby Atmos compatibility
- Neural noise reduction
- Voice enhancement
- Spatial rendering
- Live effects workflow
- Virtual mixer
- Plugin SDK

## License

MIT License
