#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace audio32 {

// One producer owns write(), one consumer owns read() and clear().
// Reads and writes return sample counts, including interleaved I/O.
class AudioBuffer {
public:
    explicit AudioBuffer(std::size_t capacityBytes = 1024 * 1024);

    std::size_t capacityFrames(std::uint32_t channels) const noexcept;
    std::size_t availableRead() const noexcept;
    std::size_t availableWrite() const noexcept;
    // Discard already published samples without resetting the producer's cursor.
    void clear() noexcept;

    std::size_t write(std::span<const float> samples) noexcept;
    std::size_t read(std::span<float> samples) noexcept;
    std::size_t writeInterleaved(std::span<const float> samples, std::uint32_t channels) noexcept;
    std::size_t readInterleaved(std::span<float> samples, std::uint32_t channels) noexcept;

private:
    std::size_t distance(std::size_t read, std::size_t write) const noexcept;
    std::size_t advance(std::size_t cursor, std::size_t count) const noexcept;

    std::vector<float> buffer_;
    const std::size_t capacity_;
    std::atomic<std::size_t> readIndex_{0};
    std::atomic<std::size_t> writeIndex_{0};
};

namespace detail {

// Temporarily quiesce one SPSC endpoint during a control-thread transition.
// The data path makes a single attempt and never waits for the control thread.
class BufferEndpoint {
public:
    explicit BufferEndpoint(bool enabled = true) noexcept : state_(enabled ? open : 0) {}

    bool enabled() const noexcept;
    bool tryEnter() noexcept;
    void leave() noexcept;
    void suspend() noexcept;
    void resume() noexcept;

private:
    static constexpr unsigned open = 1;
    static constexpr unsigned active = 2;
    std::atomic<unsigned> state_;
};

} // namespace detail

} // namespace audio32
