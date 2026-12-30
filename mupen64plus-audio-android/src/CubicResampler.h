#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

/**
 * 4-point Catmull-Rom cubic stereo float resampler with seamless chunk boundary continuity
 * and zero runtime allocations after construction.
 */
class CubicResampler {
public:
    static constexpr uint32_t kChannels = 2;

    explicit CubicResampler(uint32_t scratchCapacityFrames = 4096)
        : mCapacityFrames(std::max<uint32_t>(scratchCapacityFrames, 64)),
          mScratch(static_cast<size_t>(mCapacityFrames) * kChannels, 0.0f) {
        reset();
    }

    void reset() noexcept {
        // Seed index 0 with a single silent frame representing sample[-1]
        // so the first real input sample sits at index 1 (mPhase == 1.0).
        mScratch[0] = 0.0f;
        mScratch[1] = 0.0f;
        mValidFrames = 1;
        mPhase = 1.0;
    }

    /**
     * Resamples interleaved stereo float input frames into `out`.
     *
     * @param in           Input interleaved stereo float frames.
     * @param inFrames     Number of input frames available.
     * @param out          Output interleaved stereo float buffer.
     * @param maxOutFrames Capacity of `out` in frames.
     * @param ratio        Input frames consumed per output frame (inputRate / outputRate).
     * @param outConsumed  Set to number of input frames consumed from `in`.
     * @param outProduced  Set to number of output frames written to `out`.
     */
    void process(const float* in,
                 uint32_t inFrames,
                 float* out,
                 uint32_t maxOutFrames,
                 double ratio,
                 uint32_t& outConsumed,
                 uint32_t& outProduced) noexcept {
        outConsumed = 0;
        outProduced = 0;

        if (maxOutFrames == 0 || ratio <= 0.0) {
            return;
        }

        const double safeRatio = std::clamp(ratio, 0.01, 16.0);

        while (outProduced < maxOutFrames) {
            // Pull as many input frames as fit into the scratch buffer.
            if (outConsumed < inFrames && mValidFrames < mCapacityFrames) {
                const uint32_t space = mCapacityFrames - mValidFrames;
                const uint32_t toCopy = std::min(space, inFrames - outConsumed);
                if (toCopy > 0) {
                    std::memcpy(
                        mScratch.data() + static_cast<size_t>(mValidFrames) * kChannels,
                        in + static_cast<size_t>(outConsumed) * kChannels,
                        static_cast<size_t>(toCopy) * kChannels * sizeof(float));
                    mValidFrames += toCopy;
                    outConsumed += toCopy;
                }
            }

            // Synthesize output frames using 4-point Catmull-Rom interpolation.
            const uint32_t producedBefore = outProduced;
            while (outProduced < maxOutFrames) {
                const uint32_t idx = static_cast<uint32_t>(mPhase);
                if (idx < 1) {
                    mPhase = 1.0;
                    continue;
                }
                if (idx + 2 >= mValidFrames) {
                    break;
                }

                const float t = static_cast<float>(mPhase - static_cast<double>(idx));
                const float* p0 = mScratch.data() + static_cast<size_t>(idx - 1) * kChannels;
                const float* p1 = p0 + kChannels;
                const float* p2 = p1 + kChannels;
                const float* p3 = p2 + kChannels;

                float* dst = out + static_cast<size_t>(outProduced) * kChannels;
                dst[0] = catmullRom(p0[0], p1[0], p2[0], p3[0], t);
                dst[1] = catmullRom(p0[1], p1[1], p2[1], p3[1], t);

                ++outProduced;
                mPhase += safeRatio;
            }

            // Shift out frames that will never be needed again (all indices < floor(mPhase) - 1).
            const uint32_t idx = static_cast<uint32_t>(mPhase);
            const uint32_t drop = (idx > 1) ? std::min<uint32_t>(idx - 1, mValidFrames) : 0;
            if (drop > 0) {
                const uint32_t remaining = mValidFrames - drop;
                if (remaining > 0) {
                    std::memmove(
                        mScratch.data(),
                        mScratch.data() + static_cast<size_t>(drop) * kChannels,
                        static_cast<size_t>(remaining) * kChannels * sizeof(float));
                }
                mValidFrames = remaining;
                mPhase -= static_cast<double>(drop);
            }

            // Stop if we can't pull more input and couldn't make progress.
            if (outConsumed >= inFrames && outProduced == producedBefore) {
                break;
            }
            if (outProduced == producedBefore && drop == 0 && mValidFrames == mCapacityFrames) {
                // Defensive guard against stalling if mPhase is out of range.
                break;
            }
        }
    }

private:
    static inline float catmullRom(float y0, float y1, float y2, float y3, float t) noexcept {
        const float c0 = y1;
        const float c1 = 0.5f * (y2 - y0);
        const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
        const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * t + c2) * t + c1) * t + c0;
    }

    uint32_t mCapacityFrames = 0;
    std::vector<float> mScratch;
    uint32_t mValidFrames = 0;
    double mPhase = 1.0;
};
