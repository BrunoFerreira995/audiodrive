#include "input_capture.hpp"
#include <utility>
#include <algorithm>
namespace audio32 {
AudioInputCapture::AudioInputCapture(std::size_t bytes):buffer_(bytes) {}
AudioInputCapture::~AudioInputCapture() { stop(); }
bool AudioInputCapture::initialize(std::uint32_t rate,std::uint32_t channels,std::string id,std::uint32_t period) {
    stop();
    reads_.suspend();
    buffer_.clear();
    dropped_.store(0, std::memory_order_relaxed);
    channels_ = channels;
    reads_.resume();

    NativeAudioConfig config;
    config.sampleRate=rate; config.channels=channels; config.periodFrames=period;
    config.playback=false; config.capture=true; config.inputDeviceId=std::move(id);
    return backend_.initialize(config,[this](float*,const float* input,std::uint32_t frames,std::uint32_t count) {
        if (!input) { dropped_.fetch_add(static_cast<std::uint64_t>(frames)*count,std::memory_order_relaxed); return; }
        const std::span<const float> samples(input,static_cast<std::size_t>(frames)*count);
        const auto written = buffer_.writeInterleaved(samples, count);
        if (written < samples.size()) {
            dropped_.fetch_add(samples.size() - written, std::memory_order_relaxed);
        }
    });
}
bool AudioInputCapture::start() { return backend_.start(); }
void AudioInputCapture::stop() noexcept { backend_.stop(); }
std::size_t AudioInputCapture::read(std::span<float> output) noexcept {
    if (!reads_.tryEnter()) {
        std::fill(output.begin(), output.end(), 0.0F);
        return 0;
    }
    const auto count = buffer_.readInterleaved(output, channels_);
    reads_.leave();
    return count;
}
std::size_t AudioInputCapture::availableSamples() const noexcept { return buffer_.availableRead(); }
std::uint64_t AudioInputCapture::droppedSamples() const noexcept { return dropped_.load(); }
std::int32_t AudioInputCapture::lastError() const noexcept { return backend_.lastError(); }
}
