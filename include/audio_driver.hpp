#pragma once

#include "buffer.hpp"
#include "coreaudio.hpp"
#include "dsp.hpp"
#include "mixer.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace audio32 {

class AudioDriver {
public:
    explicit AudioDriver(std::size_t bufferBytes = 1024 * 1024);
    ~AudioDriver();

    void setOutputBackend(OutputBackend backend);
    void setPeriodFrames(std::uint32_t frames);
    void setBufferSize(BufferSize size);
    std::uint32_t periodFrames() const noexcept;
    std::uint64_t starvationCount() const noexcept;
    bool initialize();
    bool start();
    void stop();

    void setSampleRate(double sampleRate);
    double sampleRate() const noexcept;

    void setChannels(std::uint32_t channels);
    std::uint32_t channels() const noexcept;

    void setOutputDeviceUid(std::string deviceUid);
    const std::string& outputDeviceUid() const noexcept;
    std::uint64_t underrunCount() const noexcept;
    std::int32_t lastBackendError() const noexcept;

    // One producer. Returns complete frames in samples, or zero during reconfiguration.
    std::size_t write(std::span<const float> interleavedSamples) noexcept;
    // Capture controls and drains are non-real-time. Disabling discards unread data.
    void setRecordingEnabled(bool enabled) noexcept;
    bool isRecordingEnabled() const noexcept;
    std::vector<float> takeRecordedSamples();
    std::uint64_t recordingDroppedSamples() const noexcept;
    void setLoopbackCaptureEnabled(bool enabled) noexcept;
    bool isLoopbackCaptureEnabled() const noexcept;
    std::vector<float> takeLoopbackSamples();
    std::uint64_t loopbackDroppedSamples() const noexcept;

    DspEngine& dsp() noexcept;
    Mixer& mixer() noexcept;

private:
    struct OutputCapture {
        explicit OutputCapture(std::size_t bytes) : buffer(bytes) {}

        void append(std::span<const float> samples, std::uint32_t channels) noexcept;
        void setEnabled(bool enabled) noexcept;
        std::vector<float> take();
        void resetFormat();

        AudioBuffer buffer;
        detail::BufferEndpoint writes{false};
        std::atomic<std::uint64_t> dropped{0};
        std::mutex consumerMutex; // Never acquired by append() or the render thread.
    };

    void setFormat(double sampleRate, std::uint32_t channels);
    void render(float* output, std::uint32_t frames, std::uint32_t channels) noexcept;

    std::atomic<double> sampleRate_{48000.0};
    std::atomic<std::uint32_t> channels_{2};
    AudioBuffer buffer_;
    detail::BufferEndpoint playbackWrites_;
    OutputCapture recording_;
    OutputCapture loopback_;
    Mixer mixer_;
    DspEngine dsp_;
    CoreAudioBackend backend_;
    std::atomic<std::uint64_t> starvations_{0};
    bool initialized_{false};
};

} // namespace audio32
