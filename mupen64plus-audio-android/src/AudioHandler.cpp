#include "AudioHandler.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace {

constexpr uint32_t kInputRingCapacityFrames = 16384;   // ~370 ms at 44.1 kHz
constexpr uint32_t kOutputRingCapacityFrames = 65536;  // ~1.36 s at 48 kHz
constexpr uint32_t kDspChunkFrames = 512;
constexpr uint32_t kDspMaxOutFrames = 4096;
constexpr uint32_t kCrossfadeFrames = 256;             // ~5.3 ms at 48 kHz
constexpr float kInt16ToFloat = 1.0f / 32768.0f;
constexpr float kFloatToInt16 = 32767.0f;

inline float clampSample(float v) noexcept {
    return std::clamp(v, -1.0f, 1.0f);
}

} // namespace

AudioHandler& AudioHandler::get() {
    static AudioHandler instance;
    return instance;
}

AudioHandler::AudioHandler()
    : mInputRing(kInputRingCapacityFrames),
      mOutputRing(kOutputRingCapacityFrames),
      mPushConvertBuf(4096 * numberOfChannels, 0.0f),
      mResampler(4096),
      mDspInputBuf(kDspChunkFrames * numberOfChannels, 0.0f),
      mDspResampledBuf(kDspMaxOutFrames * numberOfChannels, 0.0f),
      mDspOutputBuf(kDspMaxOutFrames * numberOfChannels, 0.0f) {
    mSoundTouch.setChannels(numberOfChannels);
    mSoundTouch.setSampleRate(mActiveOutputFreq);
}

AudioHandler::~AudioHandler() {
    closeAudio();
}

void AudioHandler::DebugMessage(int level, const char* message, ...) {
    void (*cb)(void*, int, const char*) = nullptr;
    void* ctx = nullptr;
    {
        std::lock_guard<std::mutex> lock(mLogMutex);
        cb = mDebugCallback;
        ctx = mDebugContext;
    }
    if (cb == nullptr || ctx == nullptr) {
        return;
    }

    char msgbuf[1024];
    va_list args;
    va_start(args, message);
    std::vsnprintf(msgbuf, sizeof(msgbuf), message, args);
    va_end(args);

    cb(ctx, level, msgbuf);
}

void AudioHandler::setLoggingFunction(void* context,
                                      void (*debugCallback)(void*, int, const char*)) {
    std::lock_guard<std::mutex> lock(mLogMutex);
    mDebugContext = context;
    mDebugCallback = debugCallback;
}

void AudioHandler::setSwapChannels(bool swapChannels) {
    mSwapChannels.store(swapChannels, std::memory_order_relaxed);
}

void AudioHandler::setHardwareBufferSize(int hardwareBufferSize) {
    mHardwareBufferSize.store(std::clamp(hardwareBufferSize, 32, 4096), std::memory_order_relaxed);
}

void AudioHandler::setTimeStretchEnabled(bool timeStretchEnabled) {
    mTimeStretchEnabled.store(timeStretchEnabled, std::memory_order_relaxed);
}

void AudioHandler::setSamplingType(int samplingType) {
    mSamplingType.store(samplingType, std::memory_order_relaxed);
}

void AudioHandler::setTargetPrimingBuffersMs(int targetBufferMs) {
    mTargetBufferMs.store(std::clamp(targetBufferMs, 8, maxBufferSizeMs), std::memory_order_relaxed);
}

void AudioHandler::setSamplingRateSelection(int samplingRateSelection) {
    mSamplingRateSelection.store(samplingRateSelection, std::memory_order_relaxed);
}

void AudioHandler::setFloatingPoint(bool floatingPoint) {
    mFloatingPoint.store(floatingPoint, std::memory_order_relaxed);
}

void AudioHandler::setVolume(int audioVolume) {
    const int clamped = std::clamp(audioVolume, 0, 100);
    DebugMessage(M64MSG_INFO, "Change volume to %d", clamped);
    mTargetVolume.store(static_cast<float>(clamped) / 100.0f, std::memory_order_relaxed);
}

void AudioHandler::forceSles(int forceSles) {
    mForceSles.store(forceSles, std::memory_order_relaxed);
}

void AudioHandler::setSpeedFactor(int speedFactor) {
    mSpeedFactor.store(std::clamp(speedFactor, 10, 300), std::memory_order_relaxed);
}

void AudioHandler::initializeAudio(int inputFreq) {
    // Ignore bogus frequencies sometimes emitted during ROM boot
    if (inputFreq < 4000) {
        return;
    }

    std::lock_guard<std::mutex> lifecycleLock(mWorkerLifecycleMutex);
    {
        std::lock_guard<std::mutex> lock(mCmdMutex);
        mRequestedInputFreq = inputFreq;
        mCmdShutdown = false;
        mCmdReconfigure = true;
    }

    if (!mWorkerRunning) {
        mInputRing.resetUnsynchronized();
        mOutputRing.resetUnsynchronized();
        mStreamRunning.store(false, std::memory_order_release);
        mWorkerHasInitialized = false;
        mWorkerAppliedPaused = false;
        mWorkerRunning = true;
        mWorkerThread = std::thread(&AudioHandler::workerLoop, this);
    }

    mCmdCv.notify_one();
}

void AudioHandler::closeAudio() {
    std::thread threadToJoin;
    {
        std::lock_guard<std::mutex> lifecycleLock(mWorkerLifecycleMutex);
        if (!mWorkerRunning) {
            mPlaybackPaused.store(false, std::memory_order_release);
            mStreamRunning.store(false, std::memory_order_release);
            mSpeedFactor.store(100, std::memory_order_relaxed);
            mAdpfHint.close();
            return;
        }

        {
            std::lock_guard<std::mutex> lock(mCmdMutex);
            mCmdShutdown = true;
            mCmdReconfigure = false;
            mCmdRestartStream = false;
        }
        mPlaybackPaused.store(true, std::memory_order_release);
        mCmdCv.notify_all();

        threadToJoin = std::move(mWorkerThread);
        mWorkerRunning = false;
    }

    if (threadToJoin.joinable()) {
        threadToJoin.join();
    }

    mInputRing.resetUnsynchronized();
    mOutputRing.resetUnsynchronized();
    mPlaybackPaused.store(false, std::memory_order_release);
    mStreamRunning.store(false, std::memory_order_release);
    mSoundTouchBufferedFrames.store(0, std::memory_order_relaxed);
    mSpeedFactor.store(100, std::memory_order_relaxed);
    mWorkerHasInitialized = false;
    mWorkerAppliedPaused = false;
    resetPacingState();
    mAdpfHint.close();
}

void AudioHandler::pausePlayback() {
    // Strictly non-blocking so Android UI thread calls never ANR
    mPlaybackPaused.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mCmdMutex);
    }
    mCmdCv.notify_one();
}

void AudioHandler::resumePlayback() {
    // Strictly non-blocking so Android UI thread calls never ANR
    mPlaybackPaused.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mCmdMutex);
    }
    mCmdCv.notify_one();
}

void AudioHandler::pushData(const int16_t* data, int frames) {
    if (data == nullptr || frames <= 0 || mPlaybackPaused.load(std::memory_order_acquire)) {
        return;
    }

    const uint32_t totalFrames = static_cast<uint32_t>(frames);
    const bool swapChannels = mSwapChannels.load(std::memory_order_relaxed);

    // Ensure pre-allocated emulator-thread scratch buffer fits this chunk
    const size_t neededFloats = static_cast<size_t>(totalFrames) * numberOfChannels;
    if (mPushConvertBuf.size() < neededFloats) {
        mPushConvertBuf.resize(neededFloats);
    }

    // Mupen64Plus stores big-endian N64 RDRAM in 32-bit host-endian words, so each stereo
    // frame [Left16 | Right16] sits in memory as [Right16, Left16]. Unswap by default.
    float* dst = mPushConvertBuf.data();
    if (!swapChannels) {
        for (uint32_t i = 0; i < totalFrames; ++i) {
            const size_t idx = static_cast<size_t>(i) * numberOfChannels;
            dst[idx] = static_cast<float>(data[idx + 1]) * kInt16ToFloat;
            dst[idx + 1] = static_cast<float>(data[idx]) * kInt16ToFloat;
        }
    } else {
        for (uint32_t i = 0; i < totalFrames; ++i) {
            const size_t idx = static_cast<size_t>(i) * numberOfChannels;
            dst[idx] = static_cast<float>(data[idx]) * kInt16ToFloat;
            dst[idx + 1] = static_cast<float>(data[idx + 1]) * kInt16ToFloat;
        }
    }

    // Wait-free write into the input SPSC ring; drop excess gracefully if severely backed up
    const uint32_t written = mInputRing.write(dst, totalFrames);
    if (written > 0) {
        {
            std::lock_guard<std::mutex> lock(mCmdMutex);
        }
        mCmdCv.notify_one();
    }
}

void AudioHandler::resetPacingState() {
    mLastWorkEndTime = {};
    mAdpfAccumWorkNanos = 0;
    mAdpfAccumTargetNanos = 0;
    mFallbackAnchorTime = {};
    mFallbackAccumulatedSec = 0.0;
    mFallbackActive = false;
}

void AudioHandler::paceEmulator(int framesPushed, int inputFreq, int speedFactorPercent) {
    if (framesPushed <= 0 || inputFreq < 4000 || mPlaybackPaused.load(std::memory_order_acquire)) {
        resetPacingState();
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    const double sf = std::clamp(static_cast<double>(speedFactorPercent) / 100.0, 0.1, 3.0);
    const double chunkSec = static_cast<double>(framesPushed) / (static_cast<double>(inputFreq) * sf);

    // Report emulator thread work duration to Android 13+ ADPF so DVFS stays responsive
    // without burning battery in busy-wait loops. Accumulate variable-sized N64 AI DMA chunks
    // into a fixed ~60 Hz window so updateTargetWorkDuration IPC is not thrashed every chunk.
    if (mLastWorkEndTime.time_since_epoch().count() != 0) {
        const auto workNanos = std::chrono::duration_cast<std::chrono::nanoseconds>(
            now - mLastWorkEndTime).count();
        const int64_t targetNanos = static_cast<int64_t>(chunkSec * 1e9);
        if (workNanos > 0 && targetNanos > 0 && workNanos < 200'000'000LL) {
            mAdpfAccumWorkNanos += workNanos;
            mAdpfAccumTargetNanos += targetNanos;
            constexpr int64_t kAdpfWindowNanos = 16'666'667LL;
            if (mAdpfAccumTargetNanos >= kAdpfWindowNanos) {
                const int64_t normalizedWork = std::max<int64_t>(
                    1,
                    static_cast<int64_t>(
                        (static_cast<double>(mAdpfAccumWorkNanos) *
                         static_cast<double>(kAdpfWindowNanos)) /
                        static_cast<double>(mAdpfAccumTargetNanos)));
                mAdpfHint.reportWork(kAdpfWindowNanos, normalizedWork);
                mAdpfAccumWorkNanos = 0;
                mAdpfAccumTargetNanos = 0;
            }
        }
    }

    double sleepSec = 0.0;

    if (mStreamRunning.load(std::memory_order_acquire)) {
        // DAC-locked pacing: use total audio buffered ahead of the Oboe hardware DAC.
        // Because the hardware DAC drains at exact 1.0x real time, there is zero crystal drift.
        mFallbackActive = false;

        const double outFreq = static_cast<double>(std::max(8000, mReportedOutputFreq.load(std::memory_order_relaxed)));
        const double targetFrames = static_cast<double>(std::max<uint32_t>(256, mReportedTargetFrames.load(std::memory_order_relaxed)));
        const double inEquivOut = static_cast<double>(mInputRing.readableFrames()) *
                                  (outFreq / (static_cast<double>(inputFreq) * sf));
        const double totalBuffered =
            static_cast<double>(mOutputRing.readableFrames()) +
            static_cast<double>(mSoundTouchBufferedFrames.load(std::memory_order_relaxed)) +
            inEquivOut;

        if (totalBuffered > targetFrames) {
            sleepSec = (totalBuffered - targetFrames) / outFreq;
        }
    } else {
        // Fallback steady_clock pacing while stream is starting, reconnecting on Bluetooth
        // hot-swap, or unavailable on broken audio hardware.
        if (!mFallbackActive) {
            mFallbackActive = true;
            mFallbackAnchorTime = now;
            mFallbackAccumulatedSec = 0.0;
        }
        mFallbackAccumulatedSec += chunkSec;
        const double elapsed = std::chrono::duration<double>(now - mFallbackAnchorTime).count();
        sleepSec = mFallbackAccumulatedSec - elapsed;

        if (sleepSec < -0.25 || sleepSec > 0.25) {
            mFallbackAnchorTime = now;
            mFallbackAccumulatedSec = 0.0;
            sleepSec = 0.0;
        }
    }

    if (sleepSec > 0.0005) {
        // Cap individual sleeps so pause/shutdown stays responsive within milliseconds.
        // Avoid busy-spinning with sched_yield(): Android high-res timers are sub-ms accurate
        // and the DAC-locked output ring self-corrects any tiny wake overshoot on the next chunk.
        const double clampedSec = std::min(sleepSec, 0.025);
        const auto sleepDur = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::duration<double>(clampedSec));
        std::this_thread::sleep_for(sleepDur);
    }

    mLastWorkEndTime = std::chrono::steady_clock::now();
}

// ============================================================================
// Oboe Real-Time Data Callback (STRICTLY lock-free, allocation-free, O(N))
// ============================================================================

oboe::DataCallbackResult AudioHandler::onAudioReady(oboe::AudioStream* /*oboeStream*/,
                                                    void* audioData,
                                                    int32_t numFrames) {
    if (audioData == nullptr || numFrames <= 0) {
        return oboe::DataCallbackResult::Continue;
    }

    const uint32_t flushGen = mFlushOutputGen.load(std::memory_order_acquire);
    if (flushGen != mLastFlushGen) {
        mOutputRing.consumerClear();
        mLastFlushGen = flushGen;
        mPriming = true;
        mCurrentGain = 0.0f;
    }

    const oboe::AudioFormat format = mStreamFormat.load(std::memory_order_relaxed);
    const int outFreq = std::max(8000, mReportedOutputFreq.load(std::memory_order_relaxed));
    // ~3 ms ramp step to prevent audible pops on pause, underrun, and volume changes
    const float fadeFrames = std::max(16.0f, static_cast<float>(outFreq) * 0.003f);
    const float gainStep = 1.0f / fadeFrames;

    auto writeSilenceWithFade = [&](uint32_t startFrame, uint32_t totalFrames) {
        const uint32_t remaining = totalFrames - startFrame;
        const float startL = mLastOutL;
        const float startR = mLastOutR;
        const uint32_t rampLen = std::min<uint32_t>(remaining, static_cast<uint32_t>(fadeFrames));

        if (format == oboe::AudioFormat::Float) {
            auto* out = static_cast<float*>(audioData) + static_cast<size_t>(startFrame) * numberOfChannels;
            if (std::fabs(startL) > 1e-6f || std::fabs(startR) > 1e-6f) {
                for (uint32_t i = 0; i < rampLen; ++i) {
                    const float w = 1.0f - (static_cast<float>(i + 1) / static_cast<float>(rampLen));
                    out[i * 2] = startL * w;
                    out[i * 2 + 1] = startR * w;
                }
            } else {
                std::memset(out, 0, static_cast<size_t>(rampLen) * numberOfChannels * sizeof(float));
            }
            if (remaining > rampLen) {
                std::memset(
                    out + static_cast<size_t>(rampLen) * numberOfChannels,
                    0,
                    static_cast<size_t>(remaining - rampLen) * numberOfChannels * sizeof(float));
            }
        } else {
            auto* out = static_cast<int16_t*>(audioData) + static_cast<size_t>(startFrame) * numberOfChannels;
            if (std::fabs(startL) > 1e-6f || std::fabs(startR) > 1e-6f) {
                for (uint32_t i = 0; i < rampLen; ++i) {
                    const float w = 1.0f - (static_cast<float>(i + 1) / static_cast<float>(rampLen));
                    out[i * 2] = static_cast<int16_t>(clampSample(startL * w) * kFloatToInt16);
                    out[i * 2 + 1] = static_cast<int16_t>(clampSample(startR * w) * kFloatToInt16);
                }
            } else {
                std::memset(out, 0, static_cast<size_t>(rampLen) * numberOfChannels * sizeof(int16_t));
            }
            if (remaining > rampLen) {
                std::memset(
                    out + static_cast<size_t>(rampLen) * numberOfChannels,
                    0,
                    static_cast<size_t>(remaining - rampLen) * numberOfChannels * sizeof(int16_t));
            }
        }
        mLastOutL = 0.0f;
        mLastOutR = 0.0f;
    };

    const uint32_t totalRequested = static_cast<uint32_t>(numFrames);

    if (mPlaybackPaused.load(std::memory_order_acquire)) {
        writeSilenceWithFade(0, totalRequested);
        mCurrentGain = 0.0f;
        return oboe::DataCallbackResult::Continue;
    }

    if (mPriming) {
        const uint32_t threshold = mPrimingThresholdFrames.load(std::memory_order_relaxed);
        if (mOutputRing.readableFrames() < threshold) {
            writeSilenceWithFade(0, totalRequested);
            return oboe::DataCallbackResult::Continue;
        }
        mPriming = false;
        mCurrentGain = 0.0f; // Fade in smoothly from zero
    }

    const float targetGain = mTargetVolume.load(std::memory_order_relaxed);
    uint32_t framesDone = 0;
    bool underrun = false;

    while (framesDone < totalRequested) {
        const uint32_t chunk = std::min(totalRequested - framesDone, kCallbackScratchFrames);
        const uint32_t got = mOutputRing.read(mCallbackScratch, chunk);

        if (got > 0) {
            if (format == oboe::AudioFormat::Float) {
                auto* out = static_cast<float*>(audioData) + static_cast<size_t>(framesDone) * numberOfChannels;
                for (uint32_t i = 0; i < got; ++i) {
                    if (mCurrentGain < targetGain) {
                        mCurrentGain = std::min(targetGain, mCurrentGain + gainStep);
                    } else if (mCurrentGain > targetGain) {
                        mCurrentGain = std::max(targetGain, mCurrentGain - gainStep);
                    }
                    const float l = clampSample(mCallbackScratch[i * 2] * mCurrentGain);
                    const float r = clampSample(mCallbackScratch[i * 2 + 1] * mCurrentGain);
                    out[i * 2] = l;
                    out[i * 2 + 1] = r;
                    mLastOutL = l;
                    mLastOutR = r;
                }
            } else {
                auto* out = static_cast<int16_t*>(audioData) + static_cast<size_t>(framesDone) * numberOfChannels;
                for (uint32_t i = 0; i < got; ++i) {
                    if (mCurrentGain < targetGain) {
                        mCurrentGain = std::min(targetGain, mCurrentGain + gainStep);
                    } else if (mCurrentGain > targetGain) {
                        mCurrentGain = std::max(targetGain, mCurrentGain - gainStep);
                    }
                    const float l = clampSample(mCallbackScratch[i * 2] * mCurrentGain);
                    const float r = clampSample(mCallbackScratch[i * 2 + 1] * mCurrentGain);
                    out[i * 2] = static_cast<int16_t>(l * kFloatToInt16);
                    out[i * 2 + 1] = static_cast<int16_t>(r * kFloatToInt16);
                    mLastOutL = l;
                    mLastOutR = r;
                }
            }
            framesDone += got;
        }

        if (got < chunk) {
            underrun = true;
            writeSilenceWithFade(framesDone, totalRequested);
            break;
        }
    }

    if (underrun) {
        mPriming = true;
        mCurrentGain = 0.0f;
    }

    if (mLatencyTuner != nullptr) {
        mLatencyTuner->tune();
    }

    return oboe::DataCallbackResult::Continue;
}

void AudioHandler::onErrorAfterClose(oboe::AudioStream* oboeStream, oboe::Result error) {
    // Ignore errors from streams that are no longer active
    if (oboeStream == nullptr || oboeStream != mActiveStreamRaw.load(std::memory_order_acquire)) {
        return;
    }

    DebugMessage(M64MSG_WARNING, "Oboe audio stream closed with error: %s; scheduling automatic recovery",
                 oboe::convertToText(error));

    mStreamRunning.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mCmdMutex);
        mCmdRestartStream = true;
    }
    mCmdCv.notify_one();
}

// ============================================================================
// Audio Worker Thread (owns Oboe stream lifecycle + DSP processing)
// ============================================================================

void AudioHandler::workerLoop() {
    bool shouldExit = false;

    while (!shouldExit) {
        {
            std::unique_lock<std::mutex> lock(mCmdMutex);
            const auto waitTimeout = mWaitingForStreamStart
                ? std::chrono::milliseconds(20)
                : std::chrono::milliseconds(8);

            mCmdCv.wait_for(lock, waitTimeout, [this] {
                const bool wantPaused = mPlaybackPaused.load(std::memory_order_acquire);
                return mCmdShutdown || mCmdReconfigure || mCmdRestartStream ||
                       (wantPaused != mWorkerAppliedPaused) ||
                       (!wantPaused && mInputRing.readableFrames() > 0);
            });

            handleCommandsLocked(lock, shouldExit);
        }

        if (shouldExit) {
            break;
        }

        // Check stream startup watchdog (if AAudio Exclusive fails to enter Started within
        // 350 ms, step down gracefully: AAudio Exclusive -> AAudio Shared -> OpenSL ES).
        if (mOutStream != nullptr && mWaitingForStreamStart &&
            !mPlaybackPaused.load(std::memory_order_acquire)) {
            const oboe::StreamState state = mOutStream->getState();
            if (state == oboe::StreamState::Started) {
                mWaitingForStreamStart = false;
                mRestartBackoffAttempts = 0;
                mStreamRunning.store(true, std::memory_order_release);
            } else if (std::chrono::steady_clock::now() - mStreamStartRequestedAt >
                       std::chrono::milliseconds(350)) {
                DebugMessage(M64MSG_WARNING,
                             "Oboe stream stuck in state %s (tier %d); trying fallback tier",
                             oboe::convertToText(state), static_cast<int>(mCurrentTier));
                mWaitingForStreamStart = false;
                closeStreamOnWorker();

                if (mCurrentTier == FallbackTier::AAudioExclusive) {
                    openStreamOnWorker(FallbackTier::AAudioShared);
                } else if (mCurrentTier == FallbackTier::AAudioShared) {
                    openStreamOnWorker(FallbackTier::OpenSLES);
                } else {
                    mStreamRunning.store(false, std::memory_order_release);
                }
            }
        }

        // Process pending audio chunks on the worker thread
        if (!mPlaybackPaused.load(std::memory_order_acquire) && mInputRing.readableFrames() > 0) {
            processDspOnWorker();
        }
    }

    closeStreamOnWorker();
}

void AudioHandler::handleCommandsLocked(std::unique_lock<std::mutex>& lock, bool& shouldExit) {
    if (mCmdShutdown) {
        shouldExit = true;
        return;
    }

    const bool doReconfigure = mCmdReconfigure;
    const bool doRestart = mCmdRestartStream;
    const int reqInputFreq = mRequestedInputFreq;

    mCmdReconfigure = false;
    mCmdRestartStream = false;

    // Release command mutex while performing Oboe IPC so UI calls never block!
    lock.unlock();

    if (doReconfigure) {
        mWorkerHasInitialized = true;
        const int desiredRateSelection = mSamplingRateSelection.load(std::memory_order_relaxed);
        const bool desiredFp = mFloatingPoint.load(std::memory_order_relaxed);
        const int desiredForceSles = mForceSles.load(std::memory_order_relaxed);
        const int desiredOutFreq = resolveDesiredOutputFreq(reqInputFreq);

        const bool streamAlreadyHealthy =
            (mOutStream != nullptr) &&
            (mOutStream->getState() != oboe::StreamState::Closed) &&
            (mOutStream->getState() != oboe::StreamState::Closing) &&
            (mOutStream->getState() != oboe::StreamState::Disconnected) &&
            (desiredRateSelection == mActiveSamplingRateSelection) &&
            (desiredRateSelection != 0 || desiredOutFreq == mActiveOutputFreq) &&
            (desiredFp == mActiveFloatingPoint) &&
            (desiredForceSles == mActiveForceSles);

        mActiveInputFreq = reqInputFreq;

        if (streamAlreadyHealthy) {
            // Live stream parameters are unchanged; just update DSP input frequency cleanly
            // without tearing down the Android audio HAL.
            configureDspOnWorker(true);
        } else {
            closeStreamOnWorker();
            const FallbackTier startTier =
                (desiredForceSles != 0) ? FallbackTier::OpenSLES : FallbackTier::AAudioExclusive;
            openStreamOnWorker(startTier);
            configureDspOnWorker(true);
        }
    } else if (doRestart) {
        // Oboe already closed the dead stream before calling onErrorAfterClose.
        mActiveStreamRaw.store(nullptr, std::memory_order_release);
        mStreamRunning.store(false, std::memory_order_release);
        mWaitingForStreamStart = false;
        mLatencyTuner.reset();
        mOutStream.reset();

        // Brief backoff on repeated disconnects to avoid tight spin loops during route switches
        if (mRestartBackoffAttempts > 0) {
            const int delayMs = std::min(500, mRestartBackoffAttempts * 50);
            std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
        }
        ++mRestartBackoffAttempts;

        const int desiredForceSles = mForceSles.load(std::memory_order_relaxed);
        const FallbackTier startTier =
            (desiredForceSles != 0) ? FallbackTier::OpenSLES : FallbackTier::AAudioExclusive;
        if (openStreamOnWorker(startTier)) {
            configureDspOnWorker(true);
        }
    }

    // Level-triggered reconciliation between desired mPlaybackPaused and actual Oboe stream state.
    const bool wantPaused = mPlaybackPaused.load(std::memory_order_acquire);
    if (wantPaused) {
        const bool needStop =
            !mWorkerAppliedPaused ||
            (mOutStream != nullptr &&
             (mOutStream->getState() == oboe::StreamState::Starting ||
              mOutStream->getState() == oboe::StreamState::Started));
        if (needStop) {
            mStreamRunning.store(false, std::memory_order_release);
            mWaitingForStreamStart = false;
            if (mOutStream != nullptr) {
                const oboe::StreamState st = mOutStream->getState();
                if (st == oboe::StreamState::Starting || st == oboe::StreamState::Started) {
                    mOutStream->requestStop();
                }
            }
            mInputRing.consumerClear();
            mFlushOutputGen.fetch_add(1, std::memory_order_acq_rel);
            mSoundTouch.clear();
            mSoundTouchBufferedFrames.store(0, std::memory_order_relaxed);
            mResampler.reset();
            mDrcIntegral = 0.0;
            mStretchIntegral = 0.0;
            mStretchEnterTimer = 0.0;
            mStretchExitTimer = 0.0;
            mSoundTouchActive = false;
        }
        mWorkerAppliedPaused = true;
    } else if (mWorkerHasInitialized) {
        if (mWorkerAppliedPaused) {
            mInputRing.consumerClear();
            mFlushOutputGen.fetch_add(1, std::memory_order_acq_rel);
            mResampler.reset();
            mSoundTouch.clear();
            mSoundTouchBufferedFrames.store(0, std::memory_order_relaxed);
            mWorkerAppliedPaused = false;
        }

        if (mOutStream == nullptr) {
            const int desiredForceSles = mForceSles.load(std::memory_order_relaxed);
            const FallbackTier startTier =
                (desiredForceSles != 0) ? FallbackTier::OpenSLES : FallbackTier::AAudioExclusive;
            openStreamOnWorker(startTier);
            configureDspOnWorker(true);
        } else {
            const oboe::StreamState st = mOutStream->getState();
            if (st == oboe::StreamState::Started) {
                mWaitingForStreamStart = false;
                mStreamRunning.store(true, std::memory_order_release);
            } else if (st == oboe::StreamState::Starting) {
                // Already starting; let the startup watchdog observe transition to Started
            } else if (st == oboe::StreamState::Open ||
                       st == oboe::StreamState::Paused ||
                       st == oboe::StreamState::Pausing ||
                       st == oboe::StreamState::Stopped ||
                       st == oboe::StreamState::Stopping) {
                if (st == oboe::StreamState::Pausing || st == oboe::StreamState::Stopping) {
                    oboe::StreamState nextState = oboe::StreamState::Unknown;
                    mOutStream->waitForStateChange(st, &nextState, 50'000'000LL);
                }
                const oboe::Result res = mOutStream->requestStart();
                if (res == oboe::Result::OK) {
                    mStreamStartRequestedAt = std::chrono::steady_clock::now();
                    mWaitingForStreamStart = true;
                    if (mOutStream->getState() == oboe::StreamState::Started) {
                        mWaitingForStreamStart = false;
                        mStreamRunning.store(true, std::memory_order_release);
                    }
                } else {
                    closeStreamOnWorker();
                    const int desiredForceSles = mForceSles.load(std::memory_order_relaxed);
                    const FallbackTier startTier =
                        (desiredForceSles != 0) ? FallbackTier::OpenSLES : FallbackTier::AAudioExclusive;
                    openStreamOnWorker(startTier);
                    configureDspOnWorker(true);
                }
            } else {
                // Stream is Closed/Closing/Disconnected/Uninitialized; reopen fresh
                closeStreamOnWorker();
                const int desiredForceSles = mForceSles.load(std::memory_order_relaxed);
                const FallbackTier startTier =
                    (desiredForceSles != 0) ? FallbackTier::OpenSLES : FallbackTier::AAudioExclusive;
                openStreamOnWorker(startTier);
                configureDspOnWorker(true);
            }
        }
    }

    lock.lock();
}

int AudioHandler::resolveDesiredOutputFreq(int inputFreq) const {
    const int rateSelection = mSamplingRateSelection.load(std::memory_order_relaxed);
    if (rateSelection > 0) {
        return rateSelection;
    }
    if ((inputFreq / 1000) <= 11) {
        return 11025;
    } else if ((inputFreq / 1000) <= 22) {
        return 22050;
    } else if ((inputFreq / 1000) <= 32) {
        return 32000;
    }
    return 44100;
}

uint32_t AudioHandler::computeTargetOutputFrames(int outputFreq) const {
    const int userMs = std::clamp(mTargetBufferMs.load(std::memory_order_relaxed), 16, maxBufferSizeMs);
    const uint32_t fromMs = static_cast<uint32_t>(
        (static_cast<int64_t>(userMs) * outputFreq) / 1000);
    const uint32_t minBursts = static_cast<uint32_t>(std::max(1, mActiveFramesPerBurst) * 2);
    const uint32_t minFloor = static_cast<uint32_t>(outputFreq / 60); // >= ~16.7 ms
    return std::max({fromMs, minBursts, minFloor});
}

bool AudioHandler::openStreamOnWorker(FallbackTier tier) {
    mCurrentTier = tier;
    mActiveFloatingPoint = mFloatingPoint.load(std::memory_order_relaxed);
    mActiveForceSles = mForceSles.load(std::memory_order_relaxed);
    mActiveSamplingRateSelection = mSamplingRateSelection.load(std::memory_order_relaxed);

    const int desiredOutFreq = resolveDesiredOutputFreq(mActiveInputFreq);
    const int hwBurstHint = mHardwareBufferSize.load(std::memory_order_relaxed);

    oboe::DefaultStreamValues::SampleRate = static_cast<int32_t>(desiredOutFreq);
    oboe::DefaultStreamValues::FramesPerBurst = static_cast<int32_t>(hwBurstHint);

    auto tryOpen = [&](FallbackTier attemptTier, oboe::AudioFormat fmt) -> oboe::Result {
        oboe::AudioStreamBuilder builder;
        builder.setDirection(oboe::Direction::Output)
            ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
            ->setChannelCount(numberOfChannels)
            ->setFormat(fmt)
            ->setUsage(oboe::Usage::Game)
            ->setContentType(oboe::ContentType::Music)
            ->setDataCallback(this)
            ->setErrorCallback(this);

        // If user explicitly picked a rate (e.g. hardware rate or low-perf game rate),
        // request it; on AAudio with rateSelection > 0 this matches native mixer rate.
        if (attemptTier == FallbackTier::OpenSLES || mActiveSamplingRateSelection == 0) {
            builder.setSampleRate(desiredOutFreq);
        }

        if (attemptTier == FallbackTier::AAudioExclusive) {
            builder.setAudioApi(oboe::AudioApi::Unspecified);
            builder.setSharingMode(oboe::SharingMode::Exclusive);
        } else if (attemptTier == FallbackTier::AAudioShared) {
            builder.setAudioApi(oboe::AudioApi::AAudio);
            builder.setSharingMode(oboe::SharingMode::Shared);
        } else {
            builder.setAudioApi(oboe::AudioApi::OpenSLES);
            builder.setSharingMode(oboe::SharingMode::Shared);
        }

        return builder.openStream(mOutStream);
    };

    const oboe::AudioFormat preferredFmt =
        mActiveFloatingPoint ? oboe::AudioFormat::Float : oboe::AudioFormat::I16;

    oboe::Result result = oboe::Result::ErrorInternal;

    // Tiered fallback: Exclusive AAudio -> Shared AAudio -> OpenSL ES (and Float -> I16)
    const FallbackTier tiers[] = {
        FallbackTier::AAudioExclusive,
        FallbackTier::AAudioShared,
        FallbackTier::OpenSLES
    };

    for (FallbackTier attemptTier : tiers) {
        if (static_cast<int>(attemptTier) < static_cast<int>(tier)) {
            continue;
        }
        mCurrentTier = attemptTier;
        result = tryOpen(attemptTier, preferredFmt);
        if (result != oboe::Result::OK && preferredFmt == oboe::AudioFormat::Float) {
            result = tryOpen(attemptTier, oboe::AudioFormat::I16);
        }
        if (result == oboe::Result::OK && mOutStream != nullptr) {
            break;
        }
        mOutStream.reset();
    }

    if (result != oboe::Result::OK || mOutStream == nullptr) {
        DebugMessage(M64MSG_ERROR, "Failed to open Oboe audio stream: %s",
                     oboe::convertToText(result));
        mStreamRunning.store(false, std::memory_order_release);
        return false;
    }

    mActiveOutputFreq = std::max(8000, mOutStream->getSampleRate());
    mActiveFramesPerBurst = std::max(32, mOutStream->getFramesPerBurst());
    const oboe::AudioFormat actualFmt = mOutStream->getFormat();
    mStreamFormat.store(actualFmt, std::memory_order_relaxed);
    mReportedOutputFreq.store(mActiveOutputFreq, std::memory_order_relaxed);

    // Double-buffer the hardware burst and attach LatencyTuner on AAudio so devices that
    // experience xruns automatically step up buffer size without manual user guesswork.
    const int32_t initialBufferFrames = mActiveFramesPerBurst * 2;
    mOutStream->setBufferSizeInFrames(initialBufferFrames);
    if (mOutStream->getAudioApi() == oboe::AudioApi::AAudio) {
        const int32_t maxTunedFrames = std::min(
            mOutStream->getBufferCapacityInFrames(),
            mActiveFramesPerBurst * 4);
        mLatencyTuner = std::make_unique<oboe::LatencyTuner>(*mOutStream, maxTunedFrames);
    } else {
        mLatencyTuner.reset();
    }

    // Reset RT callback state safely BEFORE starting the stream
    mPriming = true;
    mCurrentGain = 0.0f;
    mLastOutL = 0.0f;
    mLastOutR = 0.0f;
    mLastFlushGen = mFlushOutputGen.load(std::memory_order_acquire);

    mActiveStreamRaw.store(mOutStream.get(), std::memory_order_release);

    DebugMessage(M64MSG_INFO,
                 "Opened Oboe stream: api=%s, sharing=%s, format=%s, rate=%dHz, burst=%d",
                 oboe::convertToText(mOutStream->getAudioApi()),
                 oboe::convertToText(mOutStream->getSharingMode()),
                 oboe::convertToText(actualFmt),
                 mActiveOutputFreq,
                 mActiveFramesPerBurst);

    if (!mPlaybackPaused.load(std::memory_order_acquire)) {
        const oboe::Result startRes = mOutStream->requestStart();
        if (startRes == oboe::Result::OK) {
            mStreamStartRequestedAt = std::chrono::steady_clock::now();
            mWaitingForStreamStart = true;
            if (mOutStream->getState() == oboe::StreamState::Started) {
                mWaitingForStreamStart = false;
                mStreamRunning.store(true, std::memory_order_release);
            }
        } else {
            DebugMessage(M64MSG_WARNING, "Oboe requestStart failed: %s",
                         oboe::convertToText(startRes));
        }
    }

    return true;
}

void AudioHandler::closeStreamOnWorker() {
    mStreamRunning.store(false, std::memory_order_release);
    mWaitingForStreamStart = false;
    mActiveStreamRaw.store(nullptr, std::memory_order_release);

    if (mOutStream != nullptr) {
        mOutStream->stop();
        mOutStream->close();
        mOutStream.reset();
    }
    // Stream callbacks are guaranteed stopped before destroying mLatencyTuner
    mLatencyTuner.reset();
}

void AudioHandler::configureDspOnWorker(bool resetBuffers) {
    const uint32_t targetFrames = computeTargetOutputFrames(mActiveOutputFreq);
    mReportedTargetFrames.store(targetFrames, std::memory_order_relaxed);

    // Prime to ~50% of target buffer (at least 2 hardware bursts) for quick startup + glitch cushion
    const uint32_t primingFrames = std::max<uint32_t>(
        targetFrames / 2,
        static_cast<uint32_t>(mActiveFramesPerBurst * 2));
    mPrimingThresholdFrames.store(primingFrames, std::memory_order_relaxed);

    // Tune SoundTouch for low-latency real-time emulation (~25 ms sequence window instead of ~82 ms)
    mSoundTouch.setChannels(numberOfChannels);
    mSoundTouch.setSampleRate(mActiveOutputFreq);
    mSoundTouch.setSetting(SETTING_USE_QUICKSEEK, 1);
    mSoundTouch.setSetting(SETTING_SEQUENCE_MS, 25);
    mSoundTouch.setSetting(SETTING_SEEKWINDOW_MS, 15);
    mSoundTouch.setSetting(SETTING_OVERLAP_MS, 8);
    mSoundTouch.setSetting(SETTING_USE_AA_FILTER, 0);
    mSoundTouch.setRate(1.0);
    mSoundTouch.setTempo(std::clamp(static_cast<double>(mSpeedFactor.load(std::memory_order_relaxed)) / 100.0, 0.1, 3.0));

    if (resetBuffers) {
        const double initSpeed = std::clamp(
            static_cast<double>(mSpeedFactor.load(std::memory_order_relaxed)) / 100.0, 0.1, 3.0);
        mResampler.reset();
        mSoundTouch.clear();
        mSoundTouchBufferedFrames.store(0, std::memory_order_relaxed);
        mDrcIntegral = 0.0;
        mStretchIntegral = 0.0;
        mSmoothedTempo = initSpeed;
        mLastSpeedFactor = initSpeed;
        mSoundTouchActive = false;
        mSoundTouchResampleMode = false;
        mStretchEnterTimer = 0.0;
        mStretchExitTimer = 0.0;
        mCrossfadeRemaining = 0;
        mCrossfadeTotal = 0;
        mCrossfadeLastL = 0.0f;
        mCrossfadeLastR = 0.0f;
        mFlushOutputGen.fetch_add(1, std::memory_order_acq_rel);
    }
}

void AudioHandler::processDspOnWorker() {
    const int inputFreq = std::max(4000, mActiveInputFreq);
    const int outputFreq = std::max(8000, mActiveOutputFreq);
    const uint32_t targetFrames = computeTargetOutputFrames(outputFreq);
    mReportedTargetFrames.store(targetFrames, std::memory_order_relaxed);

    const uint32_t maxLatencyFrames = std::max<uint32_t>(
        targetFrames * 3,
        static_cast<uint32_t>(outputFreq / 4)); // Cap at >= 250 ms or 3x target

    auto computeSoundTouchBufferedOutFrames = [this](double tempo) -> uint32_t {
        const uint32_t readyOut = mSoundTouch.numSamples();
        const uint32_t pendingIn = mSoundTouch.numUnprocessedSamples();
        const uint32_t pendingOut = static_cast<uint32_t>(
            static_cast<double>(pendingIn) / std::max(0.15, tempo));
        return readyOut + pendingOut;
    };

    while (!mPlaybackPaused.load(std::memory_order_acquire)) {
        // Peek instead of reading immediately so the in-flight chunk remains counted in
        // mInputRing.readableFrames() until its resampled output is written to mOutputRing;
        // otherwise paceEmulator() observes a sudden ~16 ms dip and bursts/stalls frames.
        const uint32_t inFrames = mInputRing.peek(mDspInputBuf.data(), kDspChunkFrames);
        if (inFrames == 0) {
            break;
        }
        struct InputDiscardGuard {
            SpscStereoRingBuffer& ring;
            uint32_t count;
            ~InputDiscardGuard() { ring.consumerDiscard(count); }
        } discardGuard{mInputRing, inFrames};

        const double speedFactor = std::clamp(
            static_cast<double>(mSpeedFactor.load(std::memory_order_relaxed)) / 100.0,
            0.1, 3.0);
        const bool stretchEnabled = mTimeStretchEnabled.load(std::memory_order_relaxed);
        const int samplingType = mSamplingType.load(std::memory_order_relaxed);
        // Wall-clock duration represented by this input chunk at the requested speed factor.
        const double dt = static_cast<double>(inFrames) / (static_cast<double>(inputFreq) * speedFactor);

        // Reset adaptive integrators immediately when the user changes playback speed so
        // stale windup from a previous speed or pause never throttles fast-forward/nominal speed.
        if (std::fabs(speedFactor - mLastSpeedFactor) > 0.01) {
            mLastSpeedFactor = speedFactor;
            mDrcIntegral = 0.0;
            mStretchIntegral = 0.0;
            mSmoothedTempo = speedFactor;
            if (mSoundTouchActive || mSoundTouchResampleMode) {
                mSoundTouch.setTempo(mSmoothedTempo);
            }
        }

        const double activeTempo = mSoundTouchActive ? mSmoothedTempo : speedFactor;
        const uint32_t stBuffered = (mSoundTouchActive || mSoundTouchResampleMode)
            ? computeSoundTouchBufferedOutFrames(activeTempo)
            : 0;
        mSoundTouchBufferedFrames.store(stBuffered, std::memory_order_relaxed);

        const double totalBuffered =
            static_cast<double>(mOutputRing.readableFrames()) + static_cast<double>(stBuffered);
        const double error = std::clamp(
            (totalBuffered - static_cast<double>(targetFrames)) / static_cast<double>(targetFrames),
            -1.0, 2.0);

        // --------------------------------------------------------------------
        // Case 1: Time stretching DISABLED
        // --------------------------------------------------------------------
        if (!stretchEnabled) {
            if (mSoundTouchActive) {
                mSoundTouchActive = false;
                mSoundTouch.clear();
                mSoundTouchBufferedFrames.store(0, std::memory_order_relaxed);
                mCrossfadeTotal = kCrossfadeFrames;
                mCrossfadeRemaining = kCrossfadeFrames;
            }

            // Imperceptible +/-0.5% Dynamic Rate Control eliminates DAC-vs-clock drift
            mDrcIntegral = std::clamp(mDrcIntegral + 0.02 * error * dt, -0.005, 0.005);
            const double drc = std::clamp(0.015 * error + mDrcIntegral, -0.005, 0.005);

            if (samplingType == 1) {
                // User explicitly chose SoundTouch resampling without adaptive time stretching
                if (!mSoundTouchResampleMode) {
                    mSoundTouchResampleMode = true;
                    mSoundTouch.clear();
                    mSoundTouch.setSampleRate(outputFreq);
                    mSoundTouch.setSetting(SETTING_USE_AA_FILTER, 0);
                    mSoundTouch.setRate(1.0);
                }

                uint32_t consumed = 0;
                uint32_t resampled = 0;
                const double baseRatio = static_cast<double>(inputFreq) / static_cast<double>(outputFreq);
                mResampler.process(mDspInputBuf.data(), inFrames,
                                   mDspResampledBuf.data(), kDspMaxOutFrames,
                                   baseRatio, consumed, resampled);

                const double resampleTempo = std::clamp(
                    speedFactor * (1.0 + drc), 0.1, std::max(3.0, speedFactor * 1.05));
                mSoundTouch.setTempo(resampleTempo);
                if (resampled > 0) {
                    mSoundTouch.putSamples(mDspResampledBuf.data(), resampled);
                }
                while (mSoundTouch.numSamples() > 0) {
                    const uint32_t got = mSoundTouch.receiveSamples(mDspOutputBuf.data(), kDspMaxOutFrames);
                    if (got == 0) {
                        break;
                    }
                    writeOutputFramesOnWorker(mDspOutputBuf.data(), got, maxLatencyFrames);
                }
                mSoundTouchBufferedFrames.store(
                    computeSoundTouchBufferedOutFrames(resampleTempo),
                    std::memory_order_relaxed);
            } else {
                // Fast 4-point Catmull-Rom cubic resampling with gentle drift-locking DRC
                if (mSoundTouchResampleMode) {
                    mSoundTouchResampleMode = false;
                    mSoundTouch.clear();
                    mSoundTouchBufferedFrames.store(0, std::memory_order_relaxed);
                }

                uint32_t consumed = 0;
                uint32_t produced = 0;
                const double ratio =
                    (static_cast<double>(inputFreq) * speedFactor / static_cast<double>(outputFreq)) *
                    (1.0 + drc);
                mResampler.process(mDspInputBuf.data(), inFrames,
                                   mDspOutputBuf.data(), kDspMaxOutFrames,
                                   ratio, consumed, produced);
                writeOutputFramesOnWorker(mDspOutputBuf.data(), produced, maxLatencyFrames);
            }
            continue;
        }

        // --------------------------------------------------------------------
        // Case 2: Time stretching ENABLED
        // Fast path: PI Dynamic Rate Control (+/-5%) via CubicResampler (zero WSOLA latency).
        // Slowdown/fast-forward path: Hysteresis-gated low-latency SoundTouch WSOLA.
        // --------------------------------------------------------------------
        if (mSoundTouchResampleMode) {
            mSoundTouchResampleMode = false;
            mSoundTouch.clear();
        }

        if (!mSoundTouchActive) {
            if (error >= -0.15 && mDrcIntegral < 0.0) {
                // Relax negative DRC integral once buffer is healthy so paceEmulator cannot
                // trap it below zero and falsely trip SoundTouch.
                mDrcIntegral = std::min(0.0, mDrcIntegral + 0.20 * dt);
            } else {
                mDrcIntegral = std::clamp(mDrcIntegral + 0.08 * error * dt, -0.08, 0.08);
            }
            const double control = std::clamp(0.04 * error + mDrcIntegral, -0.05, 0.05);

            const bool nonNominalSpeed = std::fabs(speedFactor - 1.0) > 0.04;
            const bool sustainedDrift = (error < -0.35 || error > 0.65 || std::fabs(mDrcIntegral) > 0.045);

            if (nonNominalSpeed) {
                mStretchEnterTimer = 1.0; // Engage pitch-preserved SoundTouch immediately
            } else if (sustainedDrift) {
                mStretchEnterTimer += dt;
            } else {
                mStretchEnterTimer = std::max(0.0, mStretchEnterTimer - dt * 2.0);
            }

            if (mStretchEnterTimer >= 0.12) {
                // Transition smoothly into low-latency SoundTouch WSOLA
                mSoundTouchActive = true;
                mStretchEnterTimer = 0.0;
                mStretchExitTimer = 0.0;
                mStretchIntegral = nonNominalSpeed ? 0.0 : std::clamp(mDrcIntegral, -0.80, 0.25);
                const double maxTempo = std::max(3.0, speedFactor * 1.10);
                mSmoothedTempo = std::clamp(speedFactor * (1.0 + mStretchIntegral), 0.15, maxTempo);

                mSoundTouch.clear();
                mSoundTouch.setSampleRate(outputFreq);
                mSoundTouch.setRate(1.0);
                mSoundTouch.setTempo(mSmoothedTempo);

                mCrossfadeTotal = kCrossfadeFrames;
                mCrossfadeRemaining = kCrossfadeFrames;
            } else {
                uint32_t consumed = 0;
                uint32_t produced = 0;
                const double ratio =
                    (static_cast<double>(inputFreq) * speedFactor / static_cast<double>(outputFreq)) *
                    (1.0 + control);
                mResampler.process(mDspInputBuf.data(), inFrames,
                                   mDspOutputBuf.data(), kDspMaxOutFrames,
                                   ratio, consumed, produced);
                writeOutputFramesOnWorker(mDspOutputBuf.data(), produced, maxLatencyFrames);
                continue;
            }
        }

        // SoundTouch WSOLA active path
        uint32_t consumed = 0;
        uint32_t resampled = 0;
        const double baseRatio = static_cast<double>(inputFreq) / static_cast<double>(outputFreq);
        mResampler.process(mDspInputBuf.data(), inFrames,
                           mDspResampledBuf.data(), kDspMaxOutFrames,
                           baseRatio, consumed, resampled);

        // Asymmetric recovery prevents integrator windup deadlock against paceEmulator():
        // paceEmulator sleeps as soon as totalBuffered > targetFrames (error > 0), so error
        // can never stay large positive to unwind a negative integral. Only integrate downward
        // when the buffer is genuinely starving (error < -0.20), and relax rapidly back to 0
        // as soon as the buffer is healthy again (error >= -0.15).
        if (error < -0.20) {
            mStretchIntegral = std::clamp(mStretchIntegral + 0.45 * error * dt, -0.80, 0.25);
        } else if (error >= -0.15) {
            if (mStretchIntegral < 0.0) {
                mStretchIntegral = std::min(0.0, mStretchIntegral + 1.50 * dt);
            } else if (error > 0.15) {
                mStretchIntegral = std::clamp(mStretchIntegral + 0.25 * (error - 0.15) * dt, -0.80, 0.25);
            } else if (mStretchIntegral > 0.0) {
                mStretchIntegral = std::max(0.0, mStretchIntegral - 0.50 * dt);
            }
        }

        const double maxTempo = std::max(3.0, speedFactor * 1.10);
        const double targetTempo = std::clamp(
            speedFactor * (1.0 + 0.15 * error + mStretchIntegral),
            0.15, maxTempo);
        const double alpha = std::min(1.0, dt * 8.0);
        mSmoothedTempo += alpha * (targetTempo - mSmoothedTempo);
        mSoundTouch.setTempo(mSmoothedTempo);

        if (resampled > 0) {
            mSoundTouch.putSamples(mDspResampledBuf.data(), resampled);
        }

        while (mSoundTouch.numSamples() > 0) {
            const uint32_t got = mSoundTouch.receiveSamples(mDspOutputBuf.data(), kDspMaxOutFrames);
            if (got == 0) {
                break;
            }
            writeOutputFramesOnWorker(mDspOutputBuf.data(), got, maxLatencyFrames);
        }
        mSoundTouchBufferedFrames.store(
            computeSoundTouchBufferedOutFrames(mSmoothedTempo),
            std::memory_order_relaxed);

        // Return smoothly to zero-latency DRC once speed stabilizes near 100%
        const bool nearNominal =
            (std::fabs(speedFactor - 1.0) <= 0.02) &&
            (std::fabs(mSmoothedTempo - 1.0) < 0.035) &&
            (std::fabs(error) < 0.25);

        if (nearNominal) {
            mStretchExitTimer += dt;
            if (mStretchExitTimer >= 0.75) {
                mSoundTouchActive = false;
                mStretchExitTimer = 0.0;
                mDrcIntegral = std::clamp(mSmoothedTempo - 1.0, -0.03, 0.03);
                mSoundTouch.clear();
                mSoundTouchBufferedFrames.store(0, std::memory_order_relaxed);
                mCrossfadeTotal = kCrossfadeFrames;
                mCrossfadeRemaining = kCrossfadeFrames;
            }
        } else {
            mStretchExitTimer = 0.0;
        }
    }
}

void AudioHandler::writeOutputFramesOnWorker(float* frames,
                                             uint32_t count,
                                             uint32_t maxLatencyFrames) {
    if (frames == nullptr || count == 0) {
        return;
    }

    // Apply smooth transition blend when switching between DRC and SoundTouch
    if (mCrossfadeRemaining > 0 && mCrossfadeTotal > 0) {
        const uint32_t blendCount = std::min(count, mCrossfadeRemaining);
        for (uint32_t i = 0; i < blendCount; ++i) {
            const float progress =
                1.0f - (static_cast<float>(mCrossfadeRemaining - i) / static_cast<float>(mCrossfadeTotal));
            const float inv = 1.0f - progress;
            frames[i * 2] = mCrossfadeLastL * inv + frames[i * 2] * progress;
            frames[i * 2 + 1] = mCrossfadeLastR * inv + frames[i * 2 + 1] * progress;
        }
        mCrossfadeRemaining -= blendCount;
    }

    mCrossfadeLastL = frames[(count - 1) * 2];
    mCrossfadeLastR = frames[(count - 1) * 2 + 1];

    // Enforce hard upper bound on output latency without touching consumer read index
    const uint32_t queued = mOutputRing.readableFrames();
    if (queued >= maxLatencyFrames) {
        return;
    }

    const uint32_t allowed = std::min(count, maxLatencyFrames - queued);
    mOutputRing.write(frames, allowed);
}
