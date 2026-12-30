#pragma once

#include "CubicResampler.h"
#include "PerformanceHint.h"
#include "SpscRingBuffer.h"
#include "m64p_config.h"

#include <SoundTouch.h>
#include <oboe/Oboe.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

class AudioHandler : public oboe::AudioStreamDataCallback,
                     public oboe::AudioStreamErrorCallback {
public:
    static AudioHandler& get();

    // Configuration setters (safe to call before initializeAudio or dynamically)
    void setSwapChannels(bool swapChannels);
    void setHardwareBufferSize(int hardwareBufferSize);
    void setTimeStretchEnabled(bool timeStretchEnabled);
    void setSamplingType(int samplingType);
    void setTargetPrimingBuffersMs(int targetBufferMs);
    void setSamplingRateSelection(int samplingRateSelection);
    void setFloatingPoint(bool floatingPoint);
    void setVolume(int audioVolume);
    void forceSles(int forceSles);
    void setSpeedFactor(int speedFactor);
    void setLoggingFunction(void* context, void (*debugCallback)(void*, int, const char*));

    // Lifecycle & stream control
    void initializeAudio(int inputFreq);
    void closeAudio();
    void pausePlayback();
    void resumePlayback();

    // Emulator-thread audio submission & DAC-locked pacing
    void pushData(const int16_t* data, int frames);
    void paceEmulator(int framesPushed, int inputFreq, int speedFactorPercent);
    void resetPacingState();

    // Oboe callbacks (real-time data thread & error thread)
    oboe::DataCallbackResult onAudioReady(oboe::AudioStream* oboeStream,
                                          void* audioData,
                                          int32_t numFrames) override;
    void onErrorAfterClose(oboe::AudioStream* oboeStream, oboe::Result error) override;

    static constexpr int defaultHardwareBufferSize = 256;
    static constexpr int defaultBufferSizeMs = 64;
    static constexpr int maxBufferSizeMs = 250;
    static constexpr int numberOfChannels = 2;
    static constexpr int defaultFreq = 33600;

private:
    enum class FallbackTier : int {
        AAudioExclusive = 0,
        AAudioShared = 1,
        OpenSLES = 2,
    };

    AudioHandler();
    ~AudioHandler() override;

    AudioHandler(const AudioHandler&) = delete;
    AudioHandler& operator=(const AudioHandler&) = delete;

    void DebugMessage(int level, const char* message, ...);

    // Worker thread main loop & stream management (worker thread ONLY)
    void workerLoop();
    void handleCommandsLocked(std::unique_lock<std::mutex>& lock, bool& shouldExit);
    bool openStreamOnWorker(FallbackTier tier);
    void closeStreamOnWorker();
    void configureDspOnWorker(bool resetBuffers);
    void processDspOnWorker();
    void writeOutputFramesOnWorker(float* frames, uint32_t count, uint32_t maxLatencyFrames);
    int resolveDesiredOutputFreq(int inputFreq) const;
    uint32_t computeTargetOutputFrames(int outputFreq) const;

    // Logging (guarded by mLogMutex so PluginShutdown cannot race worker logs)
    std::mutex mLogMutex;
    void (*mDebugCallback)(void*, int, const char*) = nullptr;
    void* mDebugContext = nullptr;

    // Configuration atomics (written by emulator/UI, read by worker/RT)
    std::atomic<bool> mSwapChannels{false};
    std::atomic<int> mHardwareBufferSize{defaultHardwareBufferSize};
    std::atomic<bool> mTimeStretchEnabled{true};
    std::atomic<int> mSamplingType{0};
    std::atomic<int> mTargetBufferMs{defaultBufferSizeMs};
    std::atomic<int> mSamplingRateSelection{0};
    std::atomic<bool> mFloatingPoint{false};
    std::atomic<float> mTargetVolume{1.0f};
    std::atomic<int> mForceSles{0};
    std::atomic<int> mSpeedFactor{100};

    // Lock-free SPSC audio queues
    // Producer: Emulator thread (AiLenChanged), Consumer: Audio worker thread
    SpscStereoRingBuffer mInputRing;
    // Producer: Audio worker thread, Consumer: Oboe RT callback (onAudioReady)
    SpscStereoRingBuffer mOutputRing;

    // Pre-allocated conversion buffer on Emulator thread (only touched in pushData)
    std::vector<float> mPushConvertBuf;

    // Worker thread coordination (never acquired by Oboe RT callback!)
    std::mutex mWorkerLifecycleMutex;
    std::thread mWorkerThread;
    bool mWorkerRunning = false;

    std::mutex mCmdMutex;
    std::condition_variable mCmdCv;
    bool mCmdShutdown = false;
    bool mCmdReconfigure = false;
    bool mCmdRestartStream = false;
    int mRequestedInputFreq = defaultFreq;

    // Pause & flush signaling (single source of truth for desired pause state)
    std::atomic<bool> mPlaybackPaused{false};
    bool mWorkerHasInitialized = false;
    bool mWorkerAppliedPaused = false;
    std::atomic<bool> mStreamRunning{false};
    std::atomic<uint32_t> mFlushOutputGen{0};
    std::atomic<uint32_t> mPrimingThresholdFrames{1024};

    // Shared status read by Emulator thread for DAC-locked pacing
    std::atomic<int> mReportedOutputFreq{48000};
    std::atomic<uint32_t> mReportedTargetFrames{3072};
    std::atomic<uint32_t> mSoundTouchBufferedFrames{0};

    // Stream ownership (modified ONLY on worker thread; raw pointer read by onErrorAfterClose)
    std::shared_ptr<oboe::AudioStream> mOutStream;
    std::atomic<oboe::AudioStream*> mActiveStreamRaw{nullptr};
    std::unique_ptr<oboe::LatencyTuner> mLatencyTuner;
    std::atomic<oboe::AudioFormat> mStreamFormat{oboe::AudioFormat::Float};
    FallbackTier mCurrentTier = FallbackTier::AAudioExclusive;
    std::chrono::steady_clock::time_point mStreamStartRequestedAt{};
    bool mWaitingForStreamStart = false;
    int mRestartBackoffAttempts = 0;

    // Worker-only DSP state
    int mActiveInputFreq = defaultFreq;
    int mActiveOutputFreq = 48000;
    int mActiveFramesPerBurst = defaultHardwareBufferSize;
    bool mActiveFloatingPoint = false;
    int mActiveForceSles = 0;
    int mActiveSamplingRateSelection = 0;

    CubicResampler mResampler;
    soundtouch::SoundTouch mSoundTouch;
    std::vector<float> mDspInputBuf;
    std::vector<float> mDspResampledBuf;
    std::vector<float> mDspOutputBuf;

    // PI Dynamic Rate Control & SoundTouch hysteresis state (worker-only)
    double mDrcIntegral = 0.0;
    double mStretchIntegral = 0.0;
    double mSmoothedTempo = 1.0;
    double mLastSpeedFactor = 1.0;
    bool mSoundTouchActive = false;
    bool mSoundTouchResampleMode = false;
    double mStretchEnterTimer = 0.0;
    double mStretchExitTimer = 0.0;

    // Smooth crossfade state when toggling between DRC and SoundTouch (worker-only)
    uint32_t mCrossfadeRemaining = 0;
    uint32_t mCrossfadeTotal = 0;
    float mCrossfadeLastL = 0.0f;
    float mCrossfadeLastR = 0.0f;

    // Oboe RT callback-only state (NEVER accessed outside onAudioReady while stream is active)
    static constexpr uint32_t kCallbackScratchFrames = 2048;
    float mCallbackScratch[kCallbackScratchFrames * numberOfChannels]{};
    uint32_t mLastFlushGen = 0;
    bool mPriming = true;
    float mCurrentGain = 0.0f;
    float mLastOutL = 0.0f;
    float mLastOutR = 0.0f;

    // Emulator-thread pacing state (accessed ONLY in paceEmulator / resetPacingState)
    AdpfPerformanceHint mAdpfHint;
    std::chrono::steady_clock::time_point mLastWorkEndTime{};
    int64_t mAdpfAccumWorkNanos = 0;
    int64_t mAdpfAccumTargetNanos = 0;
    std::chrono::steady_clock::time_point mFallbackAnchorTime{};
    double mFallbackAccumulatedSec = 0.0;
    bool mFallbackActive = false;
};
