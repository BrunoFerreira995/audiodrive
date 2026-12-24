# Audio32 Design Notes

Audio32 is structured as a small C++20 library with four main components:

- `AudioDriver`: public facade for configuration, lifecycle, and sample submission.
- `AudioBuffer`: fixed-size circular buffer for interleaved `float` samples.
- `Mixer`: channel mapping and mono/stereo expansion utilities.
- `DspEngine`: gain, limiting, and analysis hooks.
- `CoreAudioBackend`: macOS output backend boundary.
- `audio_io`: integer PCM conversion, LPCM WAV/AIFF/CAF and MP3/FLAC decoding.
- `NativeAudioBackend`: AudioUnit/ALSA/WASAPI playback and capture through pinned miniaudio.
- `AudioInputCapture`: physical-input SPSC capture with overflow reporting.
- `effect_chain`: presets and versioned settings serialization.
- `MidiMapper`: MIDI control-change mapping for DSP parameters.
- `AudioUnitPluginDescriptor`: AudioUnit packaging metadata.
- `AVFoundationIntegration`: macOS AVFoundation capability boundary.
- `simd`: scalar and ARM NEON helpers for hot DSP paths.
- `PlatformCapabilities`: macOS, ARM64, Apple Silicon, and SIMD capability reporting.
- `metal_visualization`: spectrum-bar data preparation for Metal renderers.
- `WirelessAudioCapabilities`: Bluetooth and spatial audio capability reporting.

The current macOS backend uses `AudioQueue` output with a `Float32` stream description, configurable-size output buffers (32-2048-frame presets), optional output device UID selection, and backend error reporting. The render callback reads from the preallocated circular buffer and applies in-place DSP before each buffer is re-enqueued.

`AudioDriver` can capture rendered output into bounded in-memory recording and loopback buffers. `AudioInputCapture` handles physical device input separately.

The DSP engine includes gain, limiting, three-band equalizer shaping, compressor, reverb, and delay modules. Stateful DSP storage is allocated at construction and format changes, not during normal sample processing or effect parameter updates.

The standalone gain/limiter SIMD helper selects ARM NEON on supported targets and falls back to scalar processing elsewhere; the stateful DSP engine uses its frame processing loop. Visualization support prepares normalized spectrum bar data that can be consumed by a Metal renderer without coupling the audio engine to a UI surface.

Real-time code paths should avoid allocation, blocking I/O, locks, and exceptions.

## Buffer ownership and transitions

- `AudioBuffer` is SPSC. The producer publishes a write only after copying both sides of a wrap. The consumer alone calls `read()` or `clear()`. A clear discards already published samples; a concurrent write can still finish later. Availability queries from a third thread are estimates.
- `writeInterleaved()` and `readInterleaved()` take a channel count and return **samples**, rounded down to complete frames. Reads zero-fill the unused destination, including a partial trailing frame. Use a consistent channel count until the ring is drained or cleared.
- Serialize lifecycle calls and stop all application access before destruction. Format changes stop rendering, quiesce pending playback writes and discard incompatible playback and capture data. A write overlapping the transition may return zero. When reinitializing physical input, a read denied during the transition returns zero and fills its output with silence.
- The callback never waits for capture controls. Disabling a capture closes admission, waits on the control thread for any admitted copy to finish, and discards unread samples. Drains and controls serialize per capture. The recording and loopback rings are independent.
- Overflow drops new complete frames. `recordingDroppedSamples()` and `loopbackDroppedSamples()` count lost **samples** since the corresponding capture was enabled or the format changed. Draining, disabling and repeated enables while already enabled preserve the count. A new session resets it.
- An AudioQueue priming error aborts startup, releases the queue and preserves the error for `lastBackendError()`. Retry with `start()`; frames already rendered for a failed queue are not replayed.
