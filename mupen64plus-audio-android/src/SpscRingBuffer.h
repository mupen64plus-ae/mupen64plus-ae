#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

/**
 * Wait-free Single-Producer Single-Consumer (SPSC) ring buffer for interleaved stereo float frames.
 * Capacity is rounded up to a power of two so wrap-around uses bit masking with no branches.
 */
class SpscStereoRingBuffer {
public:
    static constexpr uint32_t kChannels = 2;

    explicit SpscStereoRingBuffer(uint32_t requestedCapacityFrames) {
        uint32_t cap = 1;
        while (cap < requestedCapacityFrames) {
            cap <<= 1;
        }
        mCapacity = cap;
        mMask = cap - 1;
        mBuffer.assign(static_cast<size_t>(cap) * kChannels, 0.0f);
    }

    uint32_t capacityFrames() const noexcept {
        return mCapacity;
    }

    uint32_t readableFrames() const noexcept {
        const uint32_t w = mWritePos.load(std::memory_order_acquire);
        const uint32_t r = mReadPos.load(std::memory_order_acquire);
        return w - r;
    }

    uint32_t writableFrames() const noexcept {
        return mCapacity - readableFrames();
    }

    /**
     * Producer-only: writes up to `frames` interleaved stereo float frames.
     * Returns the number of frames actually written.
     */
    uint32_t write(const float* src, uint32_t frames) noexcept {
        if (frames == 0 || src == nullptr) {
            return 0;
        }

        const uint32_t w = mWritePos.load(std::memory_order_relaxed);
        const uint32_t r = mReadPos.load(std::memory_order_acquire);
        const uint32_t available = mCapacity - (w - r);
        const uint32_t toWrite = std::min(frames, available);
        if (toWrite == 0) {
            return 0;
        }

        const uint32_t startIdx = w & mMask;
        const uint32_t firstPart = std::min(toWrite, mCapacity - startIdx);
        const uint32_t secondPart = toWrite - firstPart;

        std::memcpy(
            mBuffer.data() + static_cast<size_t>(startIdx) * kChannels,
            src,
            static_cast<size_t>(firstPart) * kChannels * sizeof(float));

        if (secondPart > 0) {
            std::memcpy(
                mBuffer.data(),
                src + static_cast<size_t>(firstPart) * kChannels,
                static_cast<size_t>(secondPart) * kChannels * sizeof(float));
        }

        mWritePos.store(w + toWrite, std::memory_order_release);
        return toWrite;
    }

    /**
     * Consumer-only: copies up to `frames` oldest buffered frames without advancing read index.
     * Pair with consumerDiscard() after DSP output is published so total buffered counts stay continuous.
     */
    uint32_t peek(float* dst, uint32_t frames) const noexcept {
        if (frames == 0 || dst == nullptr) {
            return 0;
        }

        const uint32_t r = mReadPos.load(std::memory_order_relaxed);
        const uint32_t w = mWritePos.load(std::memory_order_acquire);
        const uint32_t available = w - r;
        const uint32_t toRead = std::min(frames, available);
        if (toRead == 0) {
            return 0;
        }

        const uint32_t startIdx = r & mMask;
        const uint32_t firstPart = std::min(toRead, mCapacity - startIdx);
        const uint32_t secondPart = toRead - firstPart;

        std::memcpy(
            dst,
            mBuffer.data() + static_cast<size_t>(startIdx) * kChannels,
            static_cast<size_t>(firstPart) * kChannels * sizeof(float));

        if (secondPart > 0) {
            std::memcpy(
                dst + static_cast<size_t>(firstPart) * kChannels,
                mBuffer.data(),
                static_cast<size_t>(secondPart) * kChannels * sizeof(float));
        }

        return toRead;
    }

    /**
     * Consumer-only: reads up to `frames` interleaved stereo float frames.
     * Returns the number of frames actually read.
     */
    uint32_t read(float* dst, uint32_t frames) noexcept {
        if (frames == 0 || dst == nullptr) {
            return 0;
        }

        const uint32_t r = mReadPos.load(std::memory_order_relaxed);
        const uint32_t w = mWritePos.load(std::memory_order_acquire);
        const uint32_t available = w - r;
        const uint32_t toRead = std::min(frames, available);
        if (toRead == 0) {
            return 0;
        }

        const uint32_t startIdx = r & mMask;
        const uint32_t firstPart = std::min(toRead, mCapacity - startIdx);
        const uint32_t secondPart = toRead - firstPart;

        std::memcpy(
            dst,
            mBuffer.data() + static_cast<size_t>(startIdx) * kChannels,
            static_cast<size_t>(firstPart) * kChannels * sizeof(float));

        if (secondPart > 0) {
            std::memcpy(
                dst + static_cast<size_t>(firstPart) * kChannels,
                mBuffer.data(),
                static_cast<size_t>(secondPart) * kChannels * sizeof(float));
        }

        mReadPos.store(r + toRead, std::memory_order_release);
        return toRead;
    }

    /**
     * Consumer-only: discards up to `frames` oldest buffered frames.
     */
    uint32_t consumerDiscard(uint32_t frames) noexcept {
        const uint32_t r = mReadPos.load(std::memory_order_relaxed);
        const uint32_t w = mWritePos.load(std::memory_order_acquire);
        const uint32_t toDiscard = std::min(frames, w - r);
        if (toDiscard > 0) {
            mReadPos.store(r + toDiscard, std::memory_order_release);
        }
        return toDiscard;
    }

    /**
     * Consumer-only: discards all currently buffered frames safely without locking.
     */
    void consumerClear() noexcept {
        const uint32_t w = mWritePos.load(std::memory_order_acquire);
        mReadPos.store(w, std::memory_order_release);
    }

    /**
     * Only call when both producer and consumer are guaranteed to be idle.
     */
    void resetUnsynchronized() noexcept {
        mWritePos.store(0, std::memory_order_relaxed);
        mReadPos.store(0, std::memory_order_relaxed);
    }

private:
    uint32_t mCapacity = 0;
    uint32_t mMask = 0;
    std::vector<float> mBuffer;

    alignas(64) std::atomic<uint32_t> mWritePos{0};
    alignas(64) std::atomic<uint32_t> mReadPos{0};
};
