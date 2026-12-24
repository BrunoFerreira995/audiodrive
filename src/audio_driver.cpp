#include "audio_driver.hpp"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace audio32 {

AudioDriver::AudioDriver(std::size_t bufferBytes)
    : buffer_(bufferBytes),
      recording_(bufferBytes),
      loopback_(bufferBytes) {}

AudioDriver::~AudioDriver() {
    stop();
}

void AudioDriver::setOutputBackend(OutputBackend backend) { stop(); backend_.setBackend(backend); initialized_=false; }
void AudioDriver::setPeriodFrames(std::uint32_t frames) { stop(); backend_.setPeriodFrames(frames); initialized_=false; }
void AudioDriver::setBufferSize(BufferSize size) { setPeriodFrames(bufferSizeFrames(size)); }
std::uint32_t AudioDriver::periodFrames() const noexcept { return backend_.periodFrames(); }
std::uint64_t AudioDriver::starvationCount() const noexcept { return starvations_.load(); }

bool AudioDriver::initialize() {
    stop();
    starvations_.store(0);
    mixer_.setOutputChannels(channels());
    dsp_.setFormat(sampleRate(), channels());
    initialized_ = backend_.initialize(sampleRate(), channels(), [this](float* output, std::uint32_t frames, std::uint32_t channels) {
        render(output, frames, channels);
    });
    return initialized_;
}

bool AudioDriver::start() {
    if (!initialized_ && !initialize()) {
        return false;
    }
    return backend_.start();
}

void AudioDriver::stop() {
    backend_.stop();
}

void AudioDriver::setFormat(double sampleRate, std::uint32_t channels) {
    stop();
    initialized_ = false;
    if (sampleRate != sampleRate_ || channels != channels_) {
        // stop() quiesces render, but the application producer may still be writing.
        recording_.resetFormat();
        loopback_.resetFormat();
        playbackWrites_.suspend();
        buffer_.clear();
        sampleRate_.store(sampleRate, std::memory_order_release);
        channels_.store(channels, std::memory_order_release);
        playbackWrites_.resume();
    }
    mixer_.setOutputChannels(channels);
    dsp_.setFormat(sampleRate, channels);
}

void AudioDriver::setSampleRate(double sampleRate) {
    const auto rate = std::isfinite(sampleRate) ? std::clamp(sampleRate, 8000.0, 384000.0) : 48000.0;
    setFormat(rate, channels());
}

double AudioDriver::sampleRate() const noexcept {
    return sampleRate_.load(std::memory_order_acquire);
}

void AudioDriver::setChannels(std::uint32_t channels) {
    setFormat(sampleRate(), std::clamp<std::uint32_t>(channels, 1, 32));
}

std::uint32_t AudioDriver::channels() const noexcept {
    return channels_.load(std::memory_order_acquire);
}

void AudioDriver::setOutputDeviceUid(std::string deviceUid) {
    stop();
    initialized_=false;
    backend_.setOutputDeviceUid(std::move(deviceUid));
}

const std::string& AudioDriver::outputDeviceUid() const noexcept {
    return backend_.outputDeviceUid();
}

std::uint64_t AudioDriver::underrunCount() const noexcept {
    return backend_.underrunCount();
}

std::int32_t AudioDriver::lastBackendError() const noexcept {
    return backend_.lastError();
}

std::size_t AudioDriver::write(std::span<const float> interleavedSamples) noexcept {
    if (!playbackWrites_.tryEnter()) return 0;
    const auto written = buffer_.writeInterleaved(interleavedSamples, channels());
    playbackWrites_.leave();
    return written;
}

void AudioDriver::OutputCapture::append(std::span<const float> samples, std::uint32_t channels) noexcept {
    if (!writes.tryEnter()) return;
    const auto written = buffer.writeInterleaved(samples, channels);
    if (written < samples.size()) {
        dropped.fetch_add(samples.size() - written, std::memory_order_relaxed);
    }
    writes.leave();
}

void AudioDriver::OutputCapture::setEnabled(bool enabled) noexcept {
    std::lock_guard lock(consumerMutex);
    if (enabled == writes.enabled()) return;
    if (enabled) {
        dropped.store(0, std::memory_order_relaxed);
        writes.resume();
    } else {
        writes.suspend();
        buffer.clear();
    }
}

std::vector<float> AudioDriver::OutputCapture::take() {
    std::lock_guard lock(consumerMutex);
    std::vector<float> samples(buffer.availableRead());
    samples.resize(buffer.read(samples));
    return samples;
}

void AudioDriver::OutputCapture::resetFormat() {
    // The backend is stopped. Serialize the discard with any outstanding drain.
    std::lock_guard lock(consumerMutex);
    buffer.clear();
    dropped.store(0, std::memory_order_relaxed);
}

void AudioDriver::setRecordingEnabled(bool enabled) noexcept {
    recording_.setEnabled(enabled);
}

bool AudioDriver::isRecordingEnabled() const noexcept {
    return recording_.writes.enabled();
}

std::vector<float> AudioDriver::takeRecordedSamples() {
    return recording_.take();
}

std::uint64_t AudioDriver::recordingDroppedSamples() const noexcept {
    return recording_.dropped.load(std::memory_order_relaxed);
}

void AudioDriver::setLoopbackCaptureEnabled(bool enabled) noexcept {
    loopback_.setEnabled(enabled);
}

bool AudioDriver::isLoopbackCaptureEnabled() const noexcept {
    return loopback_.writes.enabled();
}

std::vector<float> AudioDriver::takeLoopbackSamples() {
    return loopback_.take();
}

std::uint64_t AudioDriver::loopbackDroppedSamples() const noexcept {
    return loopback_.dropped.load(std::memory_order_relaxed);
}

DspEngine& AudioDriver::dsp() noexcept {
    return dsp_;
}

Mixer& AudioDriver::mixer() noexcept {
    return mixer_;
}

void AudioDriver::render(float* output, std::uint32_t frames, std::uint32_t channels) noexcept {
    std::span<float> out(output, static_cast<std::size_t>(frames) * channels);
    if (buffer_.readInterleaved(out, channels) < out.size()) {
        starvations_.fetch_add(1, std::memory_order_relaxed);
    }
    dsp_.process(out);
    recording_.append(out, channels);
    loopback_.append(out, channels);
}

} // namespace audio32
