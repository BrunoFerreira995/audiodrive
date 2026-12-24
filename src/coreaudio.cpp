#include "coreaudio.hpp"
#include "native_audio.hpp"

#ifdef __APPLE__
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#endif

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>
#include <vector>

namespace audio32 {

struct CoreAudioBackend::Impl {
    static constexpr std::uint32_t bufferCount = 3;

#ifdef __APPLE__
    AudioQueueRef queue = nullptr;
    std::array<AudioQueueBufferRef, bufferCount> buffers{};
    AudioStreamBasicDescription streamDescription{};
    OSStatus renderAndEnqueue(AudioQueueRef outputQueue, AudioQueueBufferRef buffer);
#endif
    NativeAudioBackend native;
#ifdef __APPLE__
    OutputBackend backend=OutputBackend::AudioQueue;
#else
    OutputBackend backend=OutputBackend::Native;
#endif
    std::uint32_t periodFrames=128;
    RenderCallback callback;
    double sampleRate = 48000.0;
    std::uint32_t channels = 2;
    std::string outputDeviceUid;
    std::atomic<bool>* running = nullptr;
    std::atomic<std::uint64_t>* underruns = nullptr;
    std::atomic<std::int32_t>* lastError = nullptr;
};

CoreAudioBackend::CoreAudioBackend() : impl_(new Impl) {
    impl_->running = &running_;
    impl_->underruns = &underruns_;
    impl_->lastError = &lastError_;
}

CoreAudioBackend::~CoreAudioBackend() {
    stop();
    delete impl_;
}

bool CoreAudioBackend::initialize(double sampleRate, std::uint32_t channels, RenderCallback callback) {
    stop();
    impl_->sampleRate = sampleRate;
    impl_->channels = channels;
    underruns_.store(0, std::memory_order_release);
    lastError_.store(0, std::memory_order_release);
    // Bound the frame size before calculating AudioQueue's 32-bit byte counts.
    if (channels == 0 || channels > 32) {
        impl_->callback = {};
        lastError_.store(-1, std::memory_order_release);
        return false;
    }
    impl_->callback = std::move(callback);
    return static_cast<bool>(impl_->callback);
}

void CoreAudioBackend::setBackend(OutputBackend backend) { stop(); impl_->backend=backend; }
OutputBackend CoreAudioBackend::backend() const noexcept { return impl_->backend; }
void CoreAudioBackend::setPeriodFrames(std::uint32_t frames) { stop(); impl_->periodFrames=std::clamp(frames,16U,8192U); }
std::uint32_t CoreAudioBackend::periodFrames() const noexcept { return impl_->periodFrames; }

void CoreAudioBackend::setOutputDeviceUid(std::string deviceUid) {
    impl_->outputDeviceUid = std::move(deviceUid);
}

const std::string& CoreAudioBackend::outputDeviceUid() const noexcept {
    return impl_->outputDeviceUid;
}

#ifdef __APPLE__
namespace {

void setError(std::atomic<std::int32_t>& destination, OSStatus status) noexcept {
    destination.store(static_cast<std::int32_t>(status), std::memory_order_release);
}

bool configureOutputDevice(AudioQueueRef queue, const std::string& outputDeviceUid, std::atomic<std::int32_t>& lastError) {
    if (outputDeviceUid.empty()) {
        return true;
    }

    CFStringRef deviceUid = CFStringCreateWithCString(nullptr, outputDeviceUid.c_str(), kCFStringEncodingUTF8);
    if (deviceUid == nullptr) {
        lastError.store(-1, std::memory_order_release);
        return false;
    }

    const auto status = AudioQueueSetProperty(queue, kAudioQueueProperty_CurrentDevice, &deviceUid, sizeof(deviceUid));
    CFRelease(deviceUid);
    if (status != noErr) {
        setError(lastError, status);
        return false;
    }

    return true;
}

} // namespace
#endif

#ifdef __APPLE__
OSStatus CoreAudioBackend::Impl::renderAndEnqueue(AudioQueueRef outputQueue, AudioQueueBufferRef buffer) {
    const auto byteSize = static_cast<std::uint32_t>(periodFrames * channels * sizeof(float));
    if (!buffer || !buffer->mAudioData || buffer->mAudioDataBytesCapacity < byteSize) {
        underruns->fetch_add(1, std::memory_order_relaxed);
        return kAudioQueueErr_InvalidBuffer;
    }
    callback(static_cast<float*>(buffer->mAudioData), periodFrames, channels);
    buffer->mAudioDataByteSize = byteSize;
    return AudioQueueEnqueueBuffer(outputQueue, buffer, 0, nullptr);
}

void CoreAudioBackend::handleOutputBuffer(void* userData, AudioQueueRef queue, AudioQueueBufferRef buffer) {
    auto* impl = static_cast<Impl*>(userData);
    if (!impl->running->load(std::memory_order_acquire)) return;
    const auto status = impl->renderAndEnqueue(queue, buffer);
    if (status != noErr) {
        setError(*impl->lastError, status);
        impl->running->store(false, std::memory_order_release);
    }
}
#endif

bool CoreAudioBackend::start() {
    if (!impl_->callback) { return false; }
    if (isRunning()) return true;
    if (impl_->backend==OutputBackend::Native) {
        NativeAudioConfig config;
        config.sampleRate=static_cast<std::uint32_t>(impl_->sampleRate);
        config.channels=impl_->channels; config.periodFrames=impl_->periodFrames;
        config.outputDeviceId=impl_->outputDeviceUid;
        const bool ok=impl_->native.initialize(config,[this](float* output,const float*,std::uint32_t frames,std::uint32_t channels) { impl_->callback(output,frames,channels); }) && impl_->native.start();
        lastError_.store(impl_->native.lastError());
        running_.store(ok); return ok;
    }
#ifndef __APPLE__
    lastError_.store(-1); return false;
#else
    // An asynchronous enqueue error can leave a stopped queue to dispose on retry.
    if (impl_->queue != nullptr) {
        stop();
    }
    lastError_.store(noErr, std::memory_order_release);

    impl_->streamDescription = {};
    impl_->streamDescription.mSampleRate = impl_->sampleRate;
    impl_->streamDescription.mFormatID = kAudioFormatLinearPCM;
    impl_->streamDescription.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagsNativeEndian;
    impl_->streamDescription.mBytesPerPacket = impl_->channels * sizeof(float);
    impl_->streamDescription.mFramesPerPacket = 1;
    impl_->streamDescription.mBytesPerFrame = impl_->channels * sizeof(float);
    impl_->streamDescription.mChannelsPerFrame = impl_->channels;
    impl_->streamDescription.mBitsPerChannel = sizeof(float) * 8;

    auto status = AudioQueueNewOutput(&impl_->streamDescription, handleOutputBuffer, impl_, nullptr, nullptr, 0, &impl_->queue);
    if (status != noErr) {
        setError(lastError_, status);
        impl_->queue = nullptr;
        return false;
    }

    if (!configureOutputDevice(impl_->queue, impl_->outputDeviceUid, lastError_)) {
        stop();
        return false;
    }

    const auto bufferBytes = static_cast<std::uint32_t>(impl_->periodFrames * impl_->channels * sizeof(float));
    for (auto& buffer : impl_->buffers) {
        status = AudioQueueAllocateBuffer(impl_->queue, bufferBytes, &buffer);
        if (status != noErr) {
            setError(lastError_, status);
            stop();
            return false;
        }
    }
    for (auto* buffer : impl_->buffers) {
        status = impl_->renderAndEnqueue(impl_->queue, buffer);
        if (status != noErr) {
            setError(lastError_, status);
            stop();
            return false;
        }
    }

    // AudioQueue may call back before AudioQueueStart returns. Never overwrite
    // an error reported by that callback with a successful running state.
    running_.store(true, std::memory_order_release);
    status = AudioQueueStart(impl_->queue, nullptr);
    if (status != noErr) {
        setError(lastError_, status);
        stop();
        return false;
    }
    if (!running_.load(std::memory_order_acquire)) {
        stop();
        return false;
    }
    return true;
#endif
}

void CoreAudioBackend::stop() {
    running_.store(false, std::memory_order_release);
    if (impl_) impl_->native.stop();
#ifdef __APPLE__
    if (impl_ != nullptr && impl_->queue != nullptr) {
        AudioQueueStop(impl_->queue, true);
        AudioQueueDispose(impl_->queue, true);
        impl_->queue = nullptr;
    }
    impl_->buffers = {};
#endif
}

bool CoreAudioBackend::isRunning() const noexcept {
    return impl_->backend==OutputBackend::Native ? impl_->native.isRunning() : running_.load(std::memory_order_acquire);
}

std::uint64_t CoreAudioBackend::underrunCount() const noexcept {
    return underruns_.load(std::memory_order_acquire);
}

std::int32_t CoreAudioBackend::lastError() const noexcept {
    return impl_->backend==OutputBackend::Native && impl_->native.lastError()!=0 ? impl_->native.lastError() : lastError_.load(std::memory_order_acquire);
}

} // namespace audio32
