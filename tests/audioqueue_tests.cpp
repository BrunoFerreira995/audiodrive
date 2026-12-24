#include "audio_driver.hpp"

#include <AudioToolbox/AudioToolbox.h>
#include <array>
#include <atomic>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

// Only this executable supplies the AudioQueue entry points. Exercise the real
// backend, including priming, without opening an audio device.
struct OpaqueAudioQueue {
    AudioQueueOutputCallback callback{};
    void* context{};
    AudioStreamPacketDescription packet{};
    std::vector<AudioQueueBufferRef> buffers;
    unsigned enqueues = 0;
    bool started = false;

    void tick() { callback(context, this, buffers.front()); }
};

namespace {
OpaqueAudioQueue queue;
unsigned failAt = 0;
bool undersized = false;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
} // namespace

extern "C" OSStatus AudioQueueNewOutput(const AudioStreamBasicDescription*, AudioQueueOutputCallback callback,
                                        void* context, CFRunLoopRef, CFStringRef, UInt32, AudioQueueRef* out) {
    queue = {};
    queue.callback = callback;
    queue.context = context;
    *out = &queue;
    return noErr;
}

extern "C" OSStatus AudioQueueAllocateBuffer(AudioQueueRef q, UInt32 bytes, AudioQueueBufferRef* out) {
    *out = new AudioQueueBuffer(new float[bytes / sizeof(float)]{}, undersized ? bytes - 1 : bytes, &q->packet, 0);
    q->buffers.push_back(*out);
    return noErr;
}

extern "C" OSStatus AudioQueueEnqueueBuffer(AudioQueueRef q, AudioQueueBufferRef buffer, UInt32,
                                            const AudioStreamPacketDescription*) {
    if (++q->enqueues == failAt || buffer->mAudioDataByteSize != buffer->mAudioDataBytesCapacity) {
        return kAudioQueueErr_InvalidBuffer;
    }
    return noErr;
}

extern "C" OSStatus AudioQueueStart(AudioQueueRef q, const AudioTimeStamp*) {
    q->started = true;
    if (failAt == 4) q->tick();
    return noErr;
}

extern "C" OSStatus AudioQueueStop(AudioQueueRef, Boolean) { return noErr; }

extern "C" OSStatus AudioQueueDispose(AudioQueueRef q, Boolean) {
    for (auto* buffer : q->buffers) {
        delete[] static_cast<float*>(buffer->mAudioData);
        delete buffer;
    }
    q->buffers.clear();
    return noErr;
}

namespace {
void testQueueRecovery() {
    audio32::AudioDriver driver;
    undersized = true;
    check(!driver.start() && driver.underrunCount() == 1, "undersized buffer accepted");
    check(queue.enqueues == 0 && queue.buffers.empty(), "partial buffer enqueued or leaked");
    undersized = false;
    for (unsigned position : {1U, 2U, 3U, 4U}) {
        failAt = position;
        check(!driver.start(), "enqueue failure reported as successful start");
        check(driver.lastBackendError() == kAudioQueueErr_InvalidBuffer, "enqueue error lost");
        check(queue.enqueues == position && queue.started == (position == 4), "continued after failed priming");
        check(queue.buffers.empty(), "failed queue not disposed");
    }
    failAt = 0;
    check(driver.start() && driver.lastBackendError() == 0, "retry after failed start");
    failAt = 4;
    queue.tick();
    check(driver.lastBackendError() == kAudioQueueErr_InvalidBuffer, "runtime enqueue error lost");
    failAt = 0;
    check(driver.start() && driver.lastBackendError() == 0, "retry after asynchronous failure");
}

void testCapture() {
    audio32::AudioDriver driver(7 * sizeof(float));
    driver.setChannels(3);
    driver.setBufferSize(audio32::BufferSize::Frames32);
    driver.setRecordingEnabled(true);
    driver.setLoopbackCaptureEnabled(true);
    const std::vector<float> data{0.125F, 0.25F, 0.5F, -0.125F, -0.25F, -0.5F};
    check(driver.write(data) == data.size() && driver.start(), "prime three-channel queue");
    const auto dropped = 3 * 32 * 3 - data.size();
    check(driver.takeRecordedSamples() == data, "recording contains a partial frame");
    check(driver.recordingDroppedSamples() == dropped && driver.loopbackDroppedSamples() == dropped,
          "incorrect overflow counts");
    driver.setRecordingEnabled(false);
    queue.tick();
    check(driver.takeRecordedSamples().empty(), "disabled recording accepted a block");
    check(driver.takeLoopbackSamples() == data, "recording affected loopback or overwrote queued frames");
    check(driver.loopbackDroppedSamples() == dropped + 32 * 3, "missed full-buffer drops");

    driver.setRecordingEnabled(true);
    check(driver.recordingDroppedSamples() == 0, "stale drop count on re-enable");
    check(driver.write(data) == data.size(), "write after wrap");
    queue.tick();
    driver.setRecordingEnabled(false);
    driver.setRecordingEnabled(true);
    check(driver.takeRecordedSamples().empty(), "prior session leaked into new recording");
    queue.tick();
    check(driver.write(data) == data.size(), "queue data before format change");
    driver.setChannels(1);
    check(driver.takeRecordedSamples().empty() && driver.takeLoopbackSamples().empty(), "mixed capture formats");
    check(driver.isRecordingEnabled() && driver.isLoopbackCaptureEnabled(), "format change disabled capture");
    check(driver.start(), "mono restart");
    check(driver.takeRecordedSamples() == std::vector<float>(7, 0), "old format replayed as mono");
    driver.setSampleRate(44100);
    check(driver.takeLoopbackSamples().empty() && driver.loopbackDroppedSamples() == 0, "rate change retained capture");
}

void stressCaptureTransitions() {
    audio32::AudioDriver driver(193 * sizeof(float));
    driver.setChannels(3);
    driver.setBufferSize(audio32::BufferSize::Frames32);
    check(driver.start(), "start capture stress");
    std::atomic<bool> done{false}, failed{false};
    std::atomic<unsigned> rendered{0};
    std::thread render([&] {
        std::array<float, 96> block{};
        for (std::size_t i = 0; i < block.size(); ++i) block[i] = (i % 3 + 1) * 0.125F;
        while (!done.load()) {
            if (driver.write(block) != block.size()) failed = true;
            queue.tick();
            ++rendered;
        }
    });
    std::thread consumer([&] {
        const auto verify = [&](const std::vector<float>& samples) {
            if (samples.size() > 192 || samples.size() % 3) failed = true;
            for (std::size_t i = 0; i < samples.size(); ++i) {
                if (samples[i] != (i % 3 + 1) * 0.125F) failed = true;
            }
        };
        while (!done.load()) {
            verify(driver.takeRecordedSamples());
            verify(driver.takeLoopbackSamples());
            std::this_thread::yield();
        }
    });
    for (unsigned i = 0; i < 500; ++i) {
        driver.setRecordingEnabled(true);
        driver.setLoopbackCaptureEnabled(true);
        const auto before = rendered.load();
        while (rendered.load() == before) std::this_thread::yield();
        driver.setRecordingEnabled(false);
        driver.setLoopbackCaptureEnabled(false);
        if (!driver.takeRecordedSamples().empty() || !driver.takeLoopbackSamples().empty()) failed = true;
    }
    done = true;
    render.join();
    consumer.join();
    check(!failed, "capture transition tore a frame or retained disabled data");
}
} // namespace

int main() {
    testQueueRecovery();
    testCapture();
    stressCaptureTransitions();
    std::cout << "AudioQueue and capture tests passed\n";
}
