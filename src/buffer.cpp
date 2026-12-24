#include "buffer.hpp"

#include <algorithm>
#include <thread>

namespace audio32 {

AudioBuffer::AudioBuffer(std::size_t capacityBytes)
    : buffer_(std::max<std::size_t>(capacityBytes / sizeof(float), 2U), 0.0F),
      capacity_(buffer_.size()) {}

std::size_t AudioBuffer::capacityFrames(std::uint32_t channels) const noexcept {
    return channels == 0 ? 0 : capacity_ / channels;
}

// Keep a wrap bit's worth of distance so full and empty are distinct even
// for non-power-of-two capacities, without relying on size_t overflow.
std::size_t AudioBuffer::distance(std::size_t read, std::size_t write) const noexcept {
    return write >= read ? write - read : 2 * capacity_ - read + write;
}

std::size_t AudioBuffer::advance(std::size_t cursor, std::size_t count) const noexcept {
    const auto next = cursor + count;
    return next >= 2 * capacity_ ? next - 2 * capacity_ : next;
}

std::size_t AudioBuffer::availableRead() const noexcept {
    const auto read = readIndex_.load(std::memory_order_acquire);
    const auto write = writeIndex_.load(std::memory_order_acquire);
    // A third-party observer may sample the cursors at different instants.
    return std::min(capacity_, distance(read, write));
}

std::size_t AudioBuffer::availableWrite() const noexcept {
    return capacity_ - availableRead();
}

void AudioBuffer::clear() noexcept {
    readIndex_.store(writeIndex_.load(std::memory_order_acquire), std::memory_order_release);
}

std::size_t AudioBuffer::write(std::span<const float> samples) noexcept {
    return writeInterleaved(samples, 1);
}

std::size_t AudioBuffer::writeInterleaved(std::span<const float> samples, std::uint32_t channels) noexcept {
    if (channels == 0) return 0;
    const auto write = writeIndex_.load(std::memory_order_relaxed);
    const auto read = readIndex_.load(std::memory_order_acquire);
    const auto available = std::min(samples.size(), capacity_ - distance(read, write));
    const auto count = available - available % channels;
    if (count == 0) return 0;

    const auto offset = write < capacity_ ? write : write - capacity_;
    const auto first = std::min(count, capacity_ - offset);
    std::copy_n(samples.data(), first, buffer_.data() + offset);
    std::copy_n(samples.data() + first, count - first, buffer_.data());
    writeIndex_.store(advance(write, count), std::memory_order_release);
    return count;
}

std::size_t AudioBuffer::read(std::span<float> samples) noexcept {
    return readInterleaved(samples, 1);
}

std::size_t AudioBuffer::readInterleaved(std::span<float> samples, std::uint32_t channels) noexcept {
    const auto read = readIndex_.load(std::memory_order_relaxed);
    const auto write = writeIndex_.load(std::memory_order_acquire);
    const auto available = std::min(samples.size(), distance(read, write));
    const auto count = channels == 0 ? 0 : available - available % channels;
    if (count != 0) {
        const auto offset = read < capacity_ ? read : read - capacity_;
        const auto first = std::min(count, capacity_ - offset);
        std::copy_n(buffer_.data() + offset, first, samples.data());
        std::copy_n(buffer_.data(), count - first, samples.data() + first);
        readIndex_.store(advance(read, count), std::memory_order_release);
    }
    auto remainder = samples.subspan(count);
    std::fill(remainder.begin(), remainder.end(), 0.0F);
    return count;
}

bool detail::BufferEndpoint::enabled() const noexcept {
    return (state_.load(std::memory_order_acquire) & open) != 0;
}

bool detail::BufferEndpoint::tryEnter() noexcept {
    unsigned expected = open;
    return state_.compare_exchange_strong(expected, open | active,
                                          std::memory_order_acquire, std::memory_order_relaxed);
}

void detail::BufferEndpoint::leave() noexcept {
    state_.fetch_and(~active, std::memory_order_release);
}

void detail::BufferEndpoint::suspend() noexcept {
    // Close admission first. At most the already admitted operation can remain.
    state_.fetch_and(~open, std::memory_order_acq_rel);
    while (state_.load(std::memory_order_acquire) & active) {
        std::this_thread::yield();
    }
}

void detail::BufferEndpoint::resume() noexcept {
    state_.fetch_or(open, std::memory_order_release);
}

} // namespace audio32
