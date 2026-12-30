#pragma once

#include <cstddef>
#include <cstdint>
#include <dlfcn.h>
#include <sys/syscall.h>
#include <unistd.h>

/**
 * Dynamically-loaded wrapper for Android 13+ (API 33) ADPF APerformanceHintManager.
 * Allows reporting periodic work durations to the Android scheduler/DVFS governor so CPU
 * frequencies stay responsive without burning battery in busy-wait loops.
 * Safely degrades to a no-op on Android 9-12 (API 28-32).
 */
class AdpfPerformanceHint {
public:
    AdpfPerformanceHint() {
        mLibHandle = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        if (mLibHandle == nullptr) {
            return;
        }
        mGetManager = reinterpret_cast<FnGetManager>(
            dlsym(mLibHandle, "APerformanceHint_getManager"));
        mCreateSession = reinterpret_cast<FnCreateSession>(
            dlsym(mLibHandle, "APerformanceHint_createSession"));
        mUpdateTarget = reinterpret_cast<FnUpdateTarget>(
            dlsym(mLibHandle, "APerformanceHint_updateTargetWorkDuration"));
        mReportActual = reinterpret_cast<FnReportActual>(
            dlsym(mLibHandle, "APerformanceHint_reportActualWorkDuration"));
        mCloseSession = reinterpret_cast<FnCloseSession>(
            dlsym(mLibHandle, "APerformanceHint_closeSession"));

        if (mGetManager && mCreateSession && mUpdateTarget && mReportActual && mCloseSession) {
            mManager = mGetManager();
        }
    }

    ~AdpfPerformanceHint() {
        close();
        if (mLibHandle != nullptr) {
            dlclose(mLibHandle);
            mLibHandle = nullptr;
        }
    }

    AdpfPerformanceHint(const AdpfPerformanceHint&) = delete;
    AdpfPerformanceHint& operator=(const AdpfPerformanceHint&) = delete;

    void reportWork(int64_t targetDurationNanos, int64_t actualDurationNanos) noexcept {
        if (mManager == nullptr || targetDurationNanos <= 0 || actualDurationNanos <= 0) {
            return;
        }

        const int32_t tid = static_cast<int32_t>(syscall(SYS_gettid));
        if (mSession == nullptr || mSessionTid != tid) {
            close();
            mSession = mCreateSession(mManager, &tid, 1, targetDurationNanos);
            mSessionTid = tid;
            mLastTargetNanos = targetDurationNanos;
        }

        if (mSession == nullptr) {
            return;
        }

        // Only update target when it shifts by more than 5% to avoid unnecessary binder traffic.
        const int64_t delta = targetDurationNanos > mLastTargetNanos
            ? (targetDurationNanos - mLastTargetNanos)
            : (mLastTargetNanos - targetDurationNanos);
        if (delta * 20 > mLastTargetNanos) {
            mUpdateTarget(mSession, targetDurationNanos);
            mLastTargetNanos = targetDurationNanos;
        }

        mReportActual(mSession, actualDurationNanos);
    }

    void close() noexcept {
        if (mSession != nullptr && mCloseSession != nullptr) {
            mCloseSession(mSession);
            mSession = nullptr;
            mSessionTid = 0;
            mLastTargetNanos = 0;
        }
    }

private:
    struct APerformanceHintManager;
    struct APerformanceHintSession;

    using FnGetManager = APerformanceHintManager* (*)();
    using FnCreateSession = APerformanceHintSession* (*)(
        APerformanceHintManager*, const int32_t*, size_t, int64_t);
    using FnUpdateTarget = int (*)(APerformanceHintSession*, int64_t);
    using FnReportActual = int (*)(APerformanceHintSession*, int64_t);
    using FnCloseSession = void (*)(APerformanceHintSession*);

    void* mLibHandle = nullptr;
    FnGetManager mGetManager = nullptr;
    FnCreateSession mCreateSession = nullptr;
    FnUpdateTarget mUpdateTarget = nullptr;
    FnReportActual mReportActual = nullptr;
    FnCloseSession mCloseSession = nullptr;

    APerformanceHintManager* mManager = nullptr;
    APerformanceHintSession* mSession = nullptr;
    int32_t mSessionTid = 0;
    int64_t mLastTargetNanos = 0;
};
