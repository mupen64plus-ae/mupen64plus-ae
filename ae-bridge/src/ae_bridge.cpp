#include <GL/EGLLoader.h>
#include "ae_bridge.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <android/log.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <zstd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <math.h>
#include <mutex>
#include <pthread.h>
#include <thread>
#include <vector>
#include <unistd.h>
#include <dlfcn.h>
#include <m64p_frontend.h>
#include <m64p_debugger.h>
#include <rc_client.h>
#include <rc_consoles.h>

extern "C" void ra_set_rich_presence_enabled(rc_client_t* client, int enabled);

#define RA_TAG "RetroAchievements"
#define RALOGI(...) __android_log_print(ANDROID_LOG_INFO,  RA_TAG, __VA_ARGS__)
#define RALOGW(...) __android_log_print(ANDROID_LOG_WARN,  RA_TAG, __VA_ARGS__)
#define RALOGE(...) __android_log_print(ANDROID_LOG_ERROR, RA_TAG, __VA_ARGS__)

EGLDisplay display = EGL_NO_DISPLAY;
EGLConfig config;
EGLContext context = EGL_NO_CONTEXT;
EGLSurface surface = EGL_NO_SURFACE;
static EGLSurface fallback_pbuffer = EGL_NO_SURFACE;
ANativeWindow* native_window = nullptr;
static ANativeWindow* bound_window = nullptr;
std::mutex nativeWindowAccess;
static std::condition_variable surfaceDetachedCv;
int isGLES2 = 1;
bool new_surface = false;
static bool detach_surface = false;
int FPSRecalcPeriod = 0;
uint32_t frameCount = 0;
int64_t oldTime;
int vsync = 0;
int oldVsync = 1;
std::atomic<bool> isPaused{false};
static bool surfaceWaitCancelled = false;
static bool detachOnQuitCore = false;
static pthread_t attachedFpsThread;

// Direct SurfaceView VSYNC presentation-time frame pacer (used when rendering straight
// to the Activity SurfaceView without an intermediate GameSurface/ShaderDrawer pass).
static std::atomic<bool> directFramePacingEnabled{false};
static std::atomic<bool> directFramePacingBypassed{false};
static std::atomic<bool> directPacerResetRequested{false};
static std::mutex vsyncInfoMutex;
static int64_t sharedVsyncAnchorNs = 0;
static int64_t sharedVsyncPeriodNs = 16666667LL;

static PFNEGLPRESENTATIONTIMEANDROIDPROC pfnEglPresentationTimeANDROID = nullptr;
static int64_t pacerLastPeriodNs = 16666667LL;
static int64_t pacerLastArrivalNs = 0;
static double pacerSmoothedIntervalNs = 0.0;
static int pacerCadenceVsyncs = 1;
static int64_t pacerLastScheduledVsyncNs = 0;
static bool pacerWasActive = false;

static void resetDirectFramePacer() {
    pacerLastArrivalNs = 0;
    pacerSmoothedIntervalNs = 0.0;
    pacerCadenceVsyncs = 1;
    pacerLastScheduledVsyncNs = 0;
    pacerWasActive = false;
}

static int64_t ceilVsyncNs(int64_t minNs, int64_t vsyncAnchorNs, int64_t periodNs) {
    const int64_t diff = minNs - vsyncAnchorNs;
    const int64_t k = (diff >= 0)
            ? ((diff + periodNs - 1) / periodNs)
            : (diff / periodNs);
    return vsyncAnchorNs + k * periodNs;
}

static int64_t snapNearestVsyncNs(int64_t targetNs, int64_t vsyncAnchorNs, int64_t periodNs) {
    const int64_t diff = targetNs - vsyncAnchorNs;
    const int64_t k = llround(static_cast<double>(diff) / static_cast<double>(periodNs));
    return vsyncAnchorNs + k * periodNs;
}

static int64_t computeDirectPresentationTimeNs(int64_t nowNs) {
    int64_t vsyncAnchorNs = 0;
    int64_t periodNs = 16666667LL;
    {
        std::lock_guard<std::mutex> lock(vsyncInfoMutex);
        vsyncAnchorNs = sharedVsyncAnchorNs;
        periodNs = sharedVsyncPeriodNs;
    }

    if (periodNs <= 0) {
        periodNs = 16666667LL;
    }
    if (llabs(periodNs - pacerLastPeriodNs) > 500000LL) {
        pacerLastScheduledVsyncNs = 0;
        pacerLastPeriodNs = periodNs;
    }

    if (pacerLastArrivalNs == 0 || (nowNs - pacerLastArrivalNs) > 250000000LL) {
        pacerSmoothedIntervalNs = 0.0;
        pacerLastScheduledVsyncNs = 0;
        pacerCadenceVsyncs = 1;
    } else {
        const int64_t rawDtNs = nowNs - pacerLastArrivalNs;
        if (rawDtNs > 0) {
            if (pacerSmoothedIntervalNs <= 0.0) {
                pacerSmoothedIntervalNs = static_cast<double>(rawDtNs);
            } else {
                pacerSmoothedIntervalNs += 0.15 * (static_cast<double>(rawDtNs) - pacerSmoothedIntervalNs);
            }
            const double ratio = pacerSmoothedIntervalNs / static_cast<double>(periodNs);
            const int nearest = std::max(1, static_cast<int>(llround(ratio)));
            const int desired = (fabs(ratio - static_cast<double>(nearest)) <= 0.18)
                    ? nearest
                    : std::max(1, static_cast<int>(floor(ratio)));
            if (pacerLastScheduledVsyncNs == 0) {
                pacerCadenceVsyncs = desired;
            } else if (desired != pacerCadenceVsyncs &&
                       fabs(ratio - static_cast<double>(pacerCadenceVsyncs)) > 0.28) {
                pacerCadenceVsyncs = desired;
            }
        }
    }
    pacerLastArrivalNs = nowNs;

    if (vsyncAnchorNs == 0) {
        return nowNs - 4000LL;
    }

    const int64_t earliestVsyncNs = ceilVsyncNs(nowNs + 2000000LL, vsyncAnchorNs, periodNs);
    const int cushionVsyncs = (pacerCadenceVsyncs >= 2) ? 1 : 0;

    int64_t scheduledVsyncNs;
    if (pacerLastScheduledVsyncNs == 0) {
        scheduledVsyncNs = earliestVsyncNs + cushionVsyncs * periodNs;
    } else {
        const int64_t targetVsyncNs = snapNearestVsyncNs(
                pacerLastScheduledVsyncNs + pacerCadenceVsyncs * periodNs, vsyncAnchorNs, periodNs);
        const int64_t maxLeadNs = (cushionVsyncs + 1LL) * periodNs + (periodNs / 2LL);
        if (targetVsyncNs < earliestVsyncNs) {
            scheduledVsyncNs = earliestVsyncNs;
        } else if ((targetVsyncNs - earliestVsyncNs) > maxLeadNs) {
            scheduledVsyncNs = earliestVsyncNs + cushionVsyncs * periodNs;
        } else {
            scheduledVsyncNs = targetVsyncNs;
        }
        // Never schedule two consecutive frames onto the same VSYNC (prevents drops).
        const int64_t minNextVsyncNs = snapNearestVsyncNs(
                pacerLastScheduledVsyncNs + periodNs, vsyncAnchorNs, periodNs);
        if (scheduledVsyncNs < minNextVsyncNs) {
            scheduledVsyncNs = minNextVsyncNs;
        }
    }

    pacerLastScheduledVsyncNs = scheduledVsyncNs;
    pacerWasActive = true;
    return scheduledVsyncNs - (periodNs / 2LL);
}

m64p_dynlib_handle CoreHandle = NULL;
ptr_CoreOverrideVidExt  CoreOverrideVidExt = NULL;
ptr_DebugMemGetPointer  DebugMemGetPointer = NULL;

void (*fpsCounterCallback)(int);

// ---------- RetroAchievements ----------
// All functions below use plain C calling convention (no JNIEnv/jclass params)
// so they can be called via JNA from Java, matching the pattern used for
// other ae-bridge functions like overrideAeVidExtFuncs().

extern JavaVM* mJavaVM;  // defined in JNI_OnLoad below

static std::recursive_mutex g_ra_mutex;
static uint64_t      g_ra_session_id = 0;
static rc_client_t*  g_rc_client  = nullptr;
static uint8_t*      g_rdram      = nullptr;

static jclass      g_ra_class                  = nullptr;
static jmethodID   g_ra_server_call            = nullptr;
static jmethodID   g_ra_achievement_triggered  = nullptr;
static jmethodID   g_ra_game_loaded            = nullptr;
static jmethodID   g_ra_game_completed         = nullptr;
static jmethodID   g_ra_leaderboard_started    = nullptr;
static jmethodID   g_ra_leaderboard_submitted  = nullptr;
static jmethodID   g_ra_leaderboard_tracker    = nullptr;
static jmethodID   g_ra_challenge_indicator    = nullptr;
static jmethodID   g_ra_progress_indicator     = nullptr;
static jmethodID   g_ra_leaderboard_scoreboard = nullptr;
static jmethodID   g_ra_server_error           = nullptr;
static jmethodID   g_ra_login_success          = nullptr;

static std::string g_achievements_json;

static std::string g_ra_host_override;

// Restore requested before the game finished identifying; applied on game load.
static std::string g_pending_progress_path;
static bool        g_has_pending_progress = false;
static void ra_apply_progress_file(const char* path);

struct PendingServerCall {
    rc_client_server_callback_t callback;
    void* callback_data;
    uint64_t session_id;
};

static JNIEnv* ra_get_env(bool* attached) {
    JNIEnv* env;
    *attached = false;
    if (mJavaVM->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK) {
        mJavaVM->AttachCurrentThread(&env, nullptr);
        *attached = true;
    }
    return env;
}

static void ra_log_callback(const char* message, const rc_client_t*) {
    RALOGI("%s", message);
}

static uint32_t ra_read_memory(uint32_t address, uint8_t* buffer, uint32_t num_bytes, rc_client_t*) {
    if (!g_rdram && DebugMemGetPointer)
        g_rdram = (uint8_t*)DebugMemGetPointer(M64P_DBG_PTR_RDRAM);
    if (!g_rdram) return 0;
    if (address >= 0x800000) return 0;
    uint32_t i;
    for (i = 0; i < num_bytes && (address + i) < 0x800000; i++)
        buffer[i] = g_rdram[address + i];
    return i;
}

static void ra_server_call(const rc_api_request_t* request,
                           rc_client_server_callback_t callback,
                           void* callback_data, rc_client_t*) {
    if (!g_ra_class || !g_ra_server_call) {
        rc_api_server_response_t resp = {};
        resp.http_status_code = RC_API_SERVER_RESPONSE_CLIENT_ERROR;
        callback(&resp, callback_data);
        return;
    }
    bool attached;
    JNIEnv* env = ra_get_env(&attached);
    auto* pending = new PendingServerCall{callback, callback_data, g_ra_session_id};
    jstring url   = env->NewStringUTF(request->url);
    jstring body  = request->post_data ? env->NewStringUTF(request->post_data) : nullptr;
    env->CallStaticVoidMethod(g_ra_class, g_ra_server_call, url, body, (jlong)(uintptr_t)pending);
    env->DeleteLocalRef(url);
    if (body) env->DeleteLocalRef(body);
    if (attached) mJavaVM->DetachCurrentThread();
}

static void ra_event_handler(const rc_client_event_t* event, rc_client_t* client) {
    switch (event->type) {
        case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED: {
            if (!g_ra_class || !g_ra_achievement_triggered) break;
            bool attached; JNIEnv* env = ra_get_env(&attached);
            jstring title      = env->NewStringUTF(event->achievement->title);
            jstring desc       = env->NewStringUTF(event->achievement->description);
            jstring badgeUrl   = env->NewStringUTF(event->achievement->badge_url ? event->achievement->badge_url : "");
            jboolean unofficial = (jboolean)(event->achievement->category == RC_CLIENT_ACHIEVEMENT_CATEGORY_UNOFFICIAL);
            env->CallStaticVoidMethod(g_ra_class, g_ra_achievement_triggered,
                                      title, desc, (jint)event->achievement->points, badgeUrl, unofficial);
            env->DeleteLocalRef(title); env->DeleteLocalRef(desc); env->DeleteLocalRef(badgeUrl);
            if (attached) mJavaVM->DetachCurrentThread();
            break;
        }
        case RC_CLIENT_EVENT_GAME_COMPLETED: {
            if (!g_ra_class || !g_ra_game_completed) break;
            const rc_client_game_t* game = rc_client_get_game_info(client);
            bool attached; JNIEnv* env = ra_get_env(&attached);
            jstring title    = env->NewStringUTF(game ? game->title : "");
            jboolean hardcore = (jboolean)rc_client_get_hardcore_enabled(client);
            jstring badgeUrl = env->NewStringUTF(game && game->badge_url ? game->badge_url : "");
            env->CallStaticVoidMethod(g_ra_class, g_ra_game_completed, title, hardcore, badgeUrl);
            env->DeleteLocalRef(title); env->DeleteLocalRef(badgeUrl);
            if (attached) mJavaVM->DetachCurrentThread();
            break;
        }
        case RC_CLIENT_EVENT_LEADERBOARD_STARTED: {
            if (!g_ra_class || !g_ra_leaderboard_started || !event->leaderboard) break;
            bool attached; JNIEnv* env = ra_get_env(&attached);
            jstring title = env->NewStringUTF(event->leaderboard->title);
            env->CallStaticVoidMethod(g_ra_class, g_ra_leaderboard_started, title);
            env->DeleteLocalRef(title);
            if (attached) mJavaVM->DetachCurrentThread();
            break;
        }
        case RC_CLIENT_EVENT_LEADERBOARD_SUBMITTED: {
            if (!g_ra_class || !g_ra_leaderboard_submitted || !event->leaderboard) break;
            bool attached; JNIEnv* env = ra_get_env(&attached);
            jstring title = env->NewStringUTF(event->leaderboard->title);
            jstring value = env->NewStringUTF(event->leaderboard->tracker_value
                                               ? event->leaderboard->tracker_value : "");
            env->CallStaticVoidMethod(g_ra_class, g_ra_leaderboard_submitted, title, value);
            env->DeleteLocalRef(title); env->DeleteLocalRef(value);
            if (attached) mJavaVM->DetachCurrentThread();
            break;
        }
        case RC_CLIENT_EVENT_LEADERBOARD_SCOREBOARD: {
            if (!g_ra_class || !g_ra_leaderboard_scoreboard || !event->leaderboard_scoreboard) break;
            bool attached; JNIEnv* env = ra_get_env(&attached);
            const rc_client_leaderboard_scoreboard_t* sb = event->leaderboard_scoreboard;
            jstring submitted = env->NewStringUTF(sb->submitted_score);
            jstring best      = env->NewStringUTF(sb->best_score);
            env->CallStaticVoidMethod(g_ra_class, g_ra_leaderboard_scoreboard,
                                      submitted, best,
                                      (jint)sb->new_rank, (jint)sb->num_entries);
            env->DeleteLocalRef(submitted); env->DeleteLocalRef(best);
            if (attached) mJavaVM->DetachCurrentThread();
            break;
        }
        case RC_CLIENT_EVENT_RESET:
            rc_client_reset(client);
            break;
        case RC_CLIENT_EVENT_SERVER_ERROR:
            if (event->server_error) {
                RALOGE("Server error [%s]: %s", event->server_error->api,
                       event->server_error->error_message);
                if (g_ra_class && g_ra_server_error) {
                    bool attached; JNIEnv* env = ra_get_env(&attached);
                    jstring api = env->NewStringUTF(event->server_error->api ? event->server_error->api : "");
                    jstring msg = env->NewStringUTF(event->server_error->error_message ? event->server_error->error_message : "unknown error");
                    env->CallStaticVoidMethod(g_ra_class, g_ra_server_error, api, msg);
                    env->DeleteLocalRef(api); env->DeleteLocalRef(msg);
                    if (attached) mJavaVM->DetachCurrentThread();
                }
            }
            break;
        case RC_CLIENT_EVENT_LEADERBOARD_FAILED:
            if (event->leaderboard)
                RALOGI("Leaderboard failed: %s", event->leaderboard->title);
            break;
        case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_SHOW:
        case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_UPDATE:
        case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_HIDE: {
            if (!g_ra_class || !g_ra_leaderboard_tracker || !event->leaderboard_tracker) break;
            bool attached; JNIEnv* env = ra_get_env(&attached);
            // type: 0=show, 1=update, 2=hide  (matches Java constants)
            jint type = (event->type == RC_CLIENT_EVENT_LEADERBOARD_TRACKER_SHOW)  ? 0 :
                        (event->type == RC_CLIENT_EVENT_LEADERBOARD_TRACKER_UPDATE) ? 1 : 2;
            jint id   = (jint)event->leaderboard_tracker->id;
            jstring display = env->NewStringUTF(event->leaderboard_tracker->display);
            env->CallStaticVoidMethod(g_ra_class, g_ra_leaderboard_tracker, type, id, display);
            env->DeleteLocalRef(display);
            if (attached) mJavaVM->DetachCurrentThread();
            break;
        }
        case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_SHOW:
        case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_HIDE: {
            if (!g_ra_class || !g_ra_challenge_indicator || !event->achievement) break;
            bool attached; JNIEnv* env = ra_get_env(&attached);
            jint type     = (event->type == RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_SHOW) ? 0 : 1;
            jint id       = (jint)event->achievement->id;
            jstring title    = env->NewStringUTF(event->achievement->title);
            // Pass badge_url for SHOW so the indicator can display the achievement icon
            const char* burl = (type == 0) ? event->achievement->badge_url : nullptr;
            jstring badgeUrl = env->NewStringUTF(burl ? burl : "");
            env->CallStaticVoidMethod(g_ra_class, g_ra_challenge_indicator, type, id, title, badgeUrl);
            env->DeleteLocalRef(title); env->DeleteLocalRef(badgeUrl);
            if (attached) mJavaVM->DetachCurrentThread();
            break;
        }
        case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW:
        case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_UPDATE: {
            if (!g_ra_class || !g_ra_progress_indicator || !event->achievement) break;
            bool attached; JNIEnv* env = ra_get_env(&attached);
            jint type     = (event->type == RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW) ? 0 : 1;
            jstring title    = env->NewStringUTF(event->achievement->title ? event->achievement->title : "");
            jstring prog     = env->NewStringUTF(event->achievement->measured_progress ? event->achievement->measured_progress : "");
            // Use badge_locked_url so the indicator shows the locked (in-progress) icon
            const char* burl = event->achievement->badge_locked_url;
            jstring badgeUrl = env->NewStringUTF(burl ? burl : "");
            env->CallStaticVoidMethod(g_ra_class, g_ra_progress_indicator, type, title, prog, badgeUrl);
            env->DeleteLocalRef(title); env->DeleteLocalRef(prog); env->DeleteLocalRef(badgeUrl);
            if (attached) mJavaVM->DetachCurrentThread();
            break;
        }
        case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_HIDE: {
            if (!g_ra_class || !g_ra_progress_indicator) break;
            bool attached; JNIEnv* env = ra_get_env(&attached);
            jstring empty = env->NewStringUTF("");
            env->CallStaticVoidMethod(g_ra_class, g_ra_progress_indicator, (jint)2, empty, empty, empty);
            env->DeleteLocalRef(empty);
            if (attached) mJavaVM->DetachCurrentThread();
            break;
        }
        case RC_CLIENT_EVENT_SUBSET_COMPLETED: {
            if (!g_ra_class || !g_ra_game_completed) break;
            bool attached; JNIEnv* env = ra_get_env(&attached);
            jstring title    = env->NewStringUTF(event->subset ? event->subset->title : "");
            jboolean hardcore = (jboolean)rc_client_get_hardcore_enabled(client);
            jstring badgeUrl = env->NewStringUTF(
                event->subset && event->subset->badge_url ? event->subset->badge_url : "");
            env->CallStaticVoidMethod(g_ra_class, g_ra_game_completed, title, hardcore, badgeUrl);
            env->DeleteLocalRef(title); env->DeleteLocalRef(badgeUrl);
            if (attached) mJavaVM->DetachCurrentThread();
            break;
        }
        case RC_CLIENT_EVENT_DISCONNECTED:
            RALOGW("Disconnected — pending unlocks will be retried");
            break;
        case RC_CLIENT_EVENT_RECONNECTED:
            RALOGI("Reconnected — pending unlocks delivered");
            break;
        default:
            break;
    }
}

static void ra_login_callback(int result, const char* error_message,
                              rc_client_t* client, void*) {
    if (result != RC_OK) {
        RALOGW("Login failed: %s", error_message ? error_message : "unknown");
        return;
    }
    const rc_client_user_t* user = rc_client_get_user_info(client);
    RALOGI("Logged in as %s (%u softcore pts)", user ? user->display_name : "?",
           user ? user->score_softcore : 0);
    if (!g_ra_class || !g_ra_login_success || !user) return;
    bool attached; JNIEnv* env = ra_get_env(&attached);
    jstring name = env->NewStringUTF(user->display_name);
    env->CallStaticVoidMethod(g_ra_class, g_ra_login_success, name, (jint)user->score_softcore);
    env->DeleteLocalRef(name);
    if (attached) mJavaVM->DetachCurrentThread();
}

// JNA-callable: create client and log in with a saved token
extern "C" DECLSPEC void rcheevosInit(const char* username, const char* token) {
    std::lock_guard<std::recursive_mutex> lock(g_ra_mutex);
    ++g_ra_session_id;
    if (g_rc_client) rc_client_destroy(g_rc_client);
    g_rdram = nullptr;
    g_has_pending_progress = false;
    g_pending_progress_path.clear();
    g_achievements_json.clear();
    g_rc_client = rc_client_create(ra_read_memory, ra_server_call);
    rc_client_enable_logging(g_rc_client, RC_CLIENT_LOG_LEVEL_INFO, ra_log_callback);
    rc_client_set_hardcore_enabled(g_rc_client, 0);
    if (!g_ra_host_override.empty()) {
        rc_client_set_host(g_rc_client, g_ra_host_override.c_str());
        RALOGI("Host override: %s", g_ra_host_override.c_str());
    }
    rc_client_set_event_handler(g_rc_client, ra_event_handler);
    // Rich presence disabled by default until explicitly enabled via rcheevosSetRichPresenceEnabled
    ra_set_rich_presence_enabled(g_rc_client, 0);
    RALOGI("Logging in as %s", username);
    rc_client_begin_login_with_token(g_rc_client, username, token, ra_login_callback, nullptr);
}

extern "C" DECLSPEC void rcheevosSetHost(const char* host) {
    if (host && host[0] != '\0') {
        g_ra_host_override = host;
    } else {
        g_ra_host_override.clear();
    }
    if (g_rc_client) {
        rc_client_set_host(g_rc_client, g_ra_host_override.empty() ? nullptr
                                                                   : g_ra_host_override.c_str());
    }
    RALOGI("Host override set to '%s'", g_ra_host_override.empty() ? "(default)"
                                                                   : g_ra_host_override.c_str());
}

// JNA-callable: enable or disable rich presence reporting to the RA server
extern "C" DECLSPEC void rcheevosSetRichPresenceEnabled(int enabled) {
    ra_set_rich_presence_enabled(g_rc_client, enabled);
    RALOGI("Rich presence %s", enabled ? "enabled" : "disabled");
}

// JNA-callable: enable or disable loading of unofficial achievements
extern "C" DECLSPEC void rcheevosSetUnofficialEnabled(int enabled) {
    if (!g_rc_client) return;
    rc_client_set_unofficial_enabled(g_rc_client, enabled);
    RALOGI("Unofficial achievements %s", enabled ? "enabled" : "disabled");
}

static void ra_game_loaded_callback(int result, const char* error_message,
                                    rc_client_t* client, void*) {
    if (result != RC_OK) {
        RALOGW("Game load failed: %s", error_message ? error_message : "unknown");
        return;
    }
    if (!g_ra_class || !g_ra_game_loaded) return;

    const rc_client_game_t* game = rc_client_get_game_info(client);
    if (!game) return;

    // Apply a restore that arrived before the game was ready. Done before the
    // achievement list is built below so the counts sent to Java reflect the
    // restored runtime rather than a fresh one.
    if (g_has_pending_progress) {
        const std::string pending = g_pending_progress_path;
        g_has_pending_progress = false;
        g_pending_progress_path.clear();
        ra_apply_progress_file(pending.empty() ? nullptr : pending.c_str());
    }

    auto esc = [](const char* s) -> std::string {
        std::string out;
        if (!s) return out;
        for (; *s; ++s) {
            if (*s == '"') out += "\\\"";
            else if (*s == '\\') out += "\\\\";
            else out += *s;
        }
        return out;
    };

    // Create the achievement list first so we can read the primary subset ID.
    // game->id is the website game ID; the primary subset has its own internal ID
    // that only appears in bucket->subset_id — it is not the same value.
    rc_client_achievement_list_t* list = rc_client_create_achievement_list(
        client,
        RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE_AND_UNOFFICIAL,
        RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);

    uint32_t primary_id = (list && list->num_buckets > 0) ? list->buckets[0].subset_id : 0;

    // Summary API filters warning achievements (ID >= 101000001), giving the correct counts.
    rc_client_user_game_summary_t summary = {};
    if (primary_id != 0)
        rc_client_get_user_subset_summary(client, primary_id, &summary);
    else
        rc_client_get_user_game_summary(client, &summary);
    int total       = (int)summary.num_core_achievements;
    int earned      = (int)summary.num_unlocked_achievements;
    int unsupported = (int)summary.num_unsupported_achievements;

    // Build JSON for the primary bucket, skipping warning achievements so the
    // list count matches the summary counts above.
    g_achievements_json.clear();
    g_achievements_json += '[';

    if (list) {
        bool first = true;
        for (uint32_t b = 0; b < list->num_buckets; b++) {
            const rc_client_achievement_bucket_t* bucket = &list->buckets[b];
            if (bucket->subset_id != primary_id) continue;
            for (uint32_t a = 0; a < bucket->num_achievements; a++) {
                const rc_client_achievement_t* ach = bucket->achievements[a];
                // RC_CLIENT_ACHIEVEMENT_WARNING_ID = 101000001 (rc_client.c, not public header).
                // The summary API already excludes these; skip them here to keep counts consistent.
                if (ach->id >= 101000001u) continue;
                bool unlocked = (ach->state == RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED);
                if (!first) g_achievements_json += ',';
                first = false;
                char buf[32];
                snprintf(buf, sizeof(buf), "%u", ach->points);
                const char* badge = unlocked ? ach->badge_url : ach->badge_locked_url;
                g_achievements_json += "{\"t\":\"" + esc(ach->title) + "\""
                    + ",\"d\":\"" + esc(ach->description) + "\""
                    + ",\"p\":" + buf
                    + ",\"b\":\"" + esc(badge ? badge : "") + "\""
                    + ",\"u\":" + (unlocked ? "1" : "0") + "}";
            }
        }
        rc_client_destroy_achievement_list(list);
    }
    g_achievements_json += ']';

    bool attached;
    JNIEnv* env = ra_get_env(&attached);
    jstring title        = env->NewStringUTF(game->title);
    jstring gameBadgeUrl = env->NewStringUTF(game->badge_url ? game->badge_url : "");
    env->CallStaticVoidMethod(g_ra_class, g_ra_game_loaded,
                              title, (jint)total, (jint)earned,
                              (jint)unsupported, gameBadgeUrl);
    env->DeleteLocalRef(title); env->DeleteLocalRef(gameBadgeUrl);
    if (attached) mJavaVM->DetachCurrentThread();
}

// JNA-callable: identify ROM from its raw bytes and load achievements
extern "C" DECLSPEC void rcheevosLoadGameData(const uint8_t* data, uint32_t size) {
    std::lock_guard<std::recursive_mutex> lock(g_ra_mutex);
    if (!g_rc_client) return;
    RALOGI("Loading game data (%u bytes)", size);
    rc_client_begin_identify_and_load_game(g_rc_client,
        RC_CONSOLE_NINTENDO_64, nullptr, data, size, ra_game_loaded_callback, nullptr);
}

// JNA-callable: returns the achievement list as a JSON array (valid until next call)
extern "C" DECLSPEC const char* rcheevosGetAchievementsJson() {
    std::lock_guard<std::recursive_mutex> lock(g_ra_mutex);
    return g_achievements_json.empty() ? "[]" : g_achievements_json.c_str();
}

// JNA-callable: Java delivers the HTTP response for a pending server call
extern "C" DECLSPEC void rcheevosServerResponse(jlong handle, jint httpStatus, const char* body) {
    auto* pending = (PendingServerCall*)(uintptr_t)handle;
    if (!pending) return;
    std::lock_guard<std::recursive_mutex> lock(g_ra_mutex);
    if (g_rc_client && pending->session_id == g_ra_session_id) {
        rc_api_server_response_t resp;
        resp.body             = body ? body : "";
        resp.body_length      = body ? (uint32_t)strlen(body) : 0;
        resp.http_status_code = (int)httpStatus;
        pending->callback(&resp, pending->callback_data);
    }
    delete pending;
}

// JNA-callable: serialize rcheevos runtime state alongside a save state file
extern "C" DECLSPEC void rcheevosSaveProgress(const char* path) {
    std::lock_guard<std::recursive_mutex> lock(g_ra_mutex);
    if (!g_rc_client || !path) return;
    size_t sz = rc_client_progress_size(g_rc_client);
    if (sz == 0) return;
    std::vector<uint8_t> buf(sz);
    if (rc_client_serialize_progress_sized(g_rc_client, buf.data(), sz) != RC_OK) {
        RALOGW("rcheevosSaveProgress: serialize failed");
        return;
    }
    FILE* f = fopen(path, "wb");
    if (!f) { RALOGW("rcheevosSaveProgress: cannot open %s", path); return; }
    uint32_t sz32 = (uint32_t)sz;
    fwrite("RCHV", 1, 4, f);
    fwrite(&sz32, 1, sizeof(sz32), f);
    fwrite(buf.data(), 1, sz, f);
    fclose(f);
    RALOGI("rcheevosSaveProgress: wrote %zu bytes to %s", sz, path);
}

// Reads a companion file and applies it to the runtime. The caller must have
// already confirmed a game is loaded -- rc_client returns RC_NO_GAME_LOADED
// otherwise, silently discarding the restore.
static void ra_apply_progress_file(const char* path) {
    if (!g_rc_client) return;
    if (!path) { rc_client_deserialize_progress_sized(g_rc_client, nullptr, 0); return; }
    FILE* f = fopen(path, "rb");
    if (!f) {
        RALOGW("rcheevosLoadProgress: no companion file %s, resetting", path);
        rc_client_deserialize_progress_sized(g_rc_client, nullptr, 0);
        return;
    }
    char marker[4] = {};
    uint32_t stored_sz = 0;
    if (fread(marker, 1, 4, f) != 4 || memcmp(marker, "RCHV", 4) != 0) {
        RALOGW("rcheevosLoadProgress: no RCHV marker in %s, resetting", path);
        fclose(f);
        rc_client_deserialize_progress_sized(g_rc_client, nullptr, 0);
        return;
    }
    if (fread(&stored_sz, 1, sizeof(stored_sz), f) != sizeof(stored_sz) || stored_sz == 0) {
        RALOGW("rcheevosLoadProgress: bad header in %s, resetting", path);
        fclose(f);
        rc_client_deserialize_progress_sized(g_rc_client, nullptr, 0);
        return;
    }
    std::vector<uint8_t> buf(stored_sz);
    size_t n = fread(buf.data(), 1, stored_sz, f);
    fclose(f);
    if (n != stored_sz) {
        RALOGW("rcheevosLoadProgress: truncated data in %s, resetting", path);
        rc_client_deserialize_progress_sized(g_rc_client, nullptr, 0);
        return;
    }
    if (rc_client_deserialize_progress_sized(g_rc_client, buf.data(), stored_sz) != RC_OK)
        RALOGW("rcheevosLoadProgress: deserialize failed for %s", path);
    else
        RALOGI("rcheevosLoadProgress: restored %u bytes from %s", stored_sz, path);
}

// JNA-callable: restore rcheevos runtime state from a save state companion file
extern "C" DECLSPEC void rcheevosLoadProgress(const char* path) {
    std::lock_guard<std::recursive_mutex> lock(g_ra_mutex);
    if (!g_rc_client) return;

    // Game identification is asynchronous (it needs a server round trip), so on
    // startup this is called while the client still has no game and rc_client
    // would reject the restore with RC_NO_GAME_LOADED. Hold the path and let
    // ra_game_loaded_callback apply it once the game is actually available.
    if (!rc_client_is_game_loaded(g_rc_client)) {
        g_pending_progress_path = path ? path : "";
        g_has_pending_progress  = true;
        RALOGI("rcheevosLoadProgress: game not loaded yet, deferring restore of %s",
               path ? path : "(reset)");
        return;
    }

    ra_apply_progress_file(path);
}

// JNA-callable: called when the emulator resets (user-initiated restart)
extern "C" DECLSPEC void rcheevosReset() {
    std::lock_guard<std::recursive_mutex> lock(g_ra_mutex);
    if (g_rc_client) rc_client_reset(g_rc_client);
}

// JNA-callable: returns the current rich presence message, or null if none
static char g_rp_buf[256];
extern "C" DECLSPEC const char* rcheevosGetRichPresence() {
    std::lock_guard<std::recursive_mutex> lock(g_ra_mutex);
    if (!g_rc_client || !rc_client_has_rich_presence(g_rc_client)) return nullptr;
    size_t n = rc_client_get_rich_presence_message(g_rc_client, g_rp_buf, sizeof(g_rp_buf));
    return n > 0 ? g_rp_buf : nullptr;
}

// JNA-callable: clean up on emulator shutdown
extern "C" DECLSPEC void rcheevosShutdown() {
    std::lock_guard<std::recursive_mutex> lock(g_ra_mutex);
    ++g_ra_session_id;
    if (g_rc_client) { rc_client_destroy(g_rc_client); g_rc_client = nullptr; }
    g_rdram = nullptr;
    g_has_pending_progress = false;
    g_pending_progress_path.clear();
    g_achievements_json.clear();
    g_rp_buf[0] = '\0';
}

// ----------------------------------------


EGLint const defaultAttributeList[] = {
        EGL_BUFFER_SIZE, 0,
        EGL_BLUE_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_RED_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 16,
        EGL_SAMPLE_BUFFERS, 0,
        EGL_SAMPLES, 0,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_NONE
};

EGLint const defaultContextAttribs[] = {
        EGL_CONTEXT_MAJOR_VERSION_KHR, 2,
        EGL_CONTEXT_MINOR_VERSION_KHR, 0,
        EGL_NONE
};

EGLint const defaultGlEs3ContextAttribs[] = {
		EGL_CONTEXT_CLIENT_VERSION, 3,
		EGL_NONE
};

EGLint const defaultGlEsContextAttribs[] = {
		EGL_CONTEXT_CLIENT_VERSION, 2,
		EGL_NONE
};

EGLint const defaultWindowAttribs[] = {
        EGL_RENDER_BUFFER, EGL_BACK_BUFFER,
        EGL_NONE
};

EGLint attribList[sizeof(defaultAttributeList) / sizeof(EGLint)];
EGLint windowAttribList[sizeof(defaultWindowAttribs) / sizeof(EGLint)];
EGLint contextAttribs[sizeof(defaultContextAttribs) / sizeof(EGLint)];

size_t FindIndex( const EGLint a[], size_t size, int value )
{
    size_t index = 0;

    while ( index < (size/sizeof(EGLint)) && a[index] != value ) ++index;

    return ( index == (size/sizeof(EGLint)) ? -1 : index );
}


JavaVM* mJavaVM;

// Library init
extern jint JNI_OnLoad(JavaVM* vm, void* reserved)
{
	mJavaVM = vm;
	JNIEnv* env;
	vm->GetEnv((void**)&env, JNI_VERSION_1_6);
	jclass clazz = env->FindClass(
        "paulscode/android/mupen64plusae/jni/RetroAchievementsManager");
	if (clazz) {
		g_ra_class = (jclass)env->NewGlobalRef(clazz);
		g_ra_server_call = env->GetStaticMethodID(clazz, "onServerCall",
            "(Ljava/lang/String;Ljava/lang/String;J)V");
		g_ra_achievement_triggered = env->GetStaticMethodID(clazz,
            "onAchievementTriggered", "(Ljava/lang/String;Ljava/lang/String;ILjava/lang/String;Z)V");
		g_ra_game_loaded = env->GetStaticMethodID(clazz,
            "onGameLoaded", "(Ljava/lang/String;IIILjava/lang/String;)V");
		g_ra_game_completed = env->GetStaticMethodID(clazz,
            "onGameCompleted", "(Ljava/lang/String;ZLjava/lang/String;)V");
		g_ra_leaderboard_started = env->GetStaticMethodID(clazz,
            "onLeaderboardStarted", "(Ljava/lang/String;)V");
		g_ra_leaderboard_submitted = env->GetStaticMethodID(clazz,
            "onLeaderboardSubmitted", "(Ljava/lang/String;Ljava/lang/String;)V");
		g_ra_leaderboard_tracker = env->GetStaticMethodID(clazz,
            "onLeaderboardTracker", "(IILjava/lang/String;)V");
		g_ra_challenge_indicator = env->GetStaticMethodID(clazz,
            "onChallengeIndicator", "(IILjava/lang/String;Ljava/lang/String;)V");
		g_ra_progress_indicator = env->GetStaticMethodID(clazz,
            "onProgressIndicator", "(ILjava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
		g_ra_leaderboard_scoreboard = env->GetStaticMethodID(clazz,
            "onLeaderboardScoreboard", "(Ljava/lang/String;Ljava/lang/String;II)V");
		g_ra_server_error = env->GetStaticMethodID(clazz,
            "onServerError", "(Ljava/lang/String;Ljava/lang/String;)V");
		g_ra_login_success = env->GetStaticMethodID(clazz,
            "onLoginSuccess", "(Ljava/lang/String;I)V");
		env->DeleteLocalRef(clazz);
	}
	return JNI_VERSION_1_6;
}

extern DECLSPEC m64p_error VidExtFuncInit()
{
	std::unique_lock<std::mutex> guard(nativeWindowAccess);

    frameCount = 0;
    struct timespec spec;
    clock_gettime(CLOCK_MONOTONIC, &spec);
    oldTime = (int64_t) spec.tv_sec * 1000000000LL + spec.tv_nsec;
    isPaused.store(false, std::memory_order_release);
    isGLES2 = 1;
    oldVsync = -1;
    resetDirectFramePacer();
    directPacerResetRequested.store(false, std::memory_order_release);
    surfaceWaitCancelled = false;
    detach_surface = false;
    surface = EGL_NO_SURFACE;
    fallback_pbuffer = EGL_NO_SURFACE;
    context = EGL_NO_CONTEXT;
    display = EGL_NO_DISPLAY;
    memcpy(attribList, defaultAttributeList, sizeof(defaultAttributeList));
    memcpy(windowAttribList, defaultWindowAttribs, sizeof(defaultWindowAttribs));
    memcpy(contextAttribs, defaultContextAttribs, sizeof(defaultContextAttribs));

    if ((display = eglGetDisplay(EGL_DEFAULT_DISPLAY)) == EGL_NO_DISPLAY) {
        LOGE("eglGetDisplay() returned error %d", eglGetError());
        return M64ERR_INVALID_STATE;
    }
    if (!eglInitialize(display, 0, 0)) {
        LOGE("eglInitialize() returned error %d", eglGetError());
        return M64ERR_INVALID_STATE;
    }

    return M64ERR_SUCCESS;
}

extern DECLSPEC m64p_error VidExtFuncListModes(m64p_2d_size *SizeArray, int *NumSizes)
{
    return M64ERR_SUCCESS;
}


extern DECLSPEC m64p_error VidExtFuncListRates(m64p_2d_size, int *, int *)
{
	return M64ERR_SUCCESS;
}

extern DECLSPEC m64p_error VidExtFuncSetMode(int Width, int Height, int BitsPerPixel, int ScreenMode, int Flags)
{
	{
		std::unique_lock<std::mutex> guard(nativeWindowAccess);

		EGLint num_config;
		if (!eglChooseConfig(display, attribList, &config, 1, &num_config)) {
			LOGE("eglChooseConfig() returned error %d", eglGetError());
			return M64ERR_INVALID_STATE;
		}
		if (num_config == 0) {
			//Try to fallback to GLES context
			eglBindAPI(EGL_OPENGL_ES_API);
			attribList[FindIndex(attribList, sizeof(attribList), EGL_RENDERABLE_TYPE) + 1] = EGL_OPENGL_ES2_BIT;
			if (!eglChooseConfig(display, attribList, &config, 1, &num_config)) {
				LOGE("eglChooseConfig() returned error %d", eglGetError());
				return M64ERR_INVALID_STATE;
			}
		}

		if (!(context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttribs))) {
			// If creating the context failed (e.g., GLideN64/ParaLLEl request OpenGL 3.3 core),
			// try creating a GLES 3 context first, then fall back to GLES 2.
			size_t rtIdx = FindIndex(attribList, sizeof(attribList), EGL_RENDERABLE_TYPE);
			if (rtIdx != static_cast<size_t>(-1)) {
				EGLint origRt = attribList[rtIdx + 1];
				attribList[rtIdx + 1] = EGL_OPENGL_ES3_BIT;
				EGLConfig es3Config = nullptr;
				EGLint es3NumConfig = 0;
				if (eglChooseConfig(display, attribList, &es3Config, 1, &es3NumConfig) && es3NumConfig > 0) {
					context = eglCreateContext(display, es3Config, EGL_NO_CONTEXT, defaultGlEs3ContextAttribs);
					if (context != EGL_NO_CONTEXT) {
						config = es3Config;
					}
				}
				if (context == EGL_NO_CONTEXT) {
					attribList[rtIdx + 1] = origRt;
				}
			}
			if (context == EGL_NO_CONTEXT &&
				!(context = eglCreateContext(display, config, EGL_NO_CONTEXT, defaultGlEs3ContextAttribs)) &&
				!(context = eglCreateContext(display, config, EGL_NO_CONTEXT, defaultGlEsContextAttribs))) {
				LOGE("eglCreateContext() returned error %d", eglGetError());
				return M64ERR_INVALID_STATE;
			}
		}
	}

	// Wait briefly for the native window to be set before continuing
	for (int waitAttempts = 0; waitAttempts < 2000; ++waitAttempts) {
		{
			std::unique_lock<std::mutex> guard(nativeWindowAccess);
			if (native_window != nullptr) {
				break;
			}
			if (surfaceWaitCancelled) {
				LOGW("VidExtFuncSetMode: Aborting wait for native window due to shutdown");
				return M64ERR_INVALID_STATE;
			}
		}
		usleep(1000);
	}

	{
		std::unique_lock<std::mutex> guard(nativeWindowAccess);
		if (surfaceWaitCancelled) {
			LOGW("VidExtFuncSetMode: Aborting surface initialization due to shutdown");
			return M64ERR_INVALID_STATE;
		}

		if (native_window != nullptr)
		{
			LOGI("VidExtFuncSetMode: Initializing surface");

			if ((surface = eglCreateWindowSurface(display, config, (EGLNativeWindowType)native_window, windowAttribList)) != EGL_NO_SURFACE)
			{
				if (eglMakeCurrent(display, surface, surface, context))
				{
					if (bound_window != nullptr) {
						ANativeWindow_release(bound_window);
					}
					bound_window = native_window;
					ANativeWindow_acquire(bound_window);

					eglSwapInterval(display, vsync);
					oldVsync = vsync;
					new_surface = false;
					detach_surface = false;
					resetDirectFramePacer();
				}
				else
				{
					LOGW("VidExtFuncSetMode: eglMakeCurrent(window) returned error %d; falling back to pbuffer", eglGetError());
					eglDestroySurface(display, surface);
					surface = EGL_NO_SURFACE;
				}
			}
			else
			{
				LOGW("VidExtFuncSetMode: eglCreateWindowSurface() returned error %d; falling back to pbuffer", eglGetError());
			}
		}

		if (surface == EGL_NO_SURFACE)
		{
			// If the Activity is currently backgrounded (e.g., a netplay client switched
			// apps while waiting for the host to start), initialize EGL on a 16x16 fallback
			// pbuffer so GFX init succeeds and promotes to the real SurfaceView on resume.
			LOGW("VidExtFuncSetMode: No active native window; initializing on fallback pbuffer");
			if (fallback_pbuffer == EGL_NO_SURFACE) {
				const EGLint pbufAttribs[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
				fallback_pbuffer = eglCreatePbufferSurface(display, config, pbufAttribs);
			}
			if (fallback_pbuffer == EGL_NO_SURFACE) {
				LOGE("VidExtFuncSetMode: eglCreatePbufferSurface() returned error %d", eglGetError());
				return M64ERR_INVALID_STATE;
			}
			if (!eglMakeCurrent(display, fallback_pbuffer, fallback_pbuffer, context)) {
				LOGE("VidExtFuncSetMode: eglMakeCurrent(pbuffer) returned error %d", eglGetError());
				eglDestroySurface(display, fallback_pbuffer);
				fallback_pbuffer = EGL_NO_SURFACE;
				return M64ERR_INVALID_STATE;
			}
			surface = fallback_pbuffer;
			detach_surface = false;
			resetDirectFramePacer();
		}

		EGLLoader::loadEGLFunctions();
		pfnEglPresentationTimeANDROID = reinterpret_cast<PFNEGLPRESENTATIONTIMEANDROIDPROC>(
				eglGetProcAddress("eglPresentationTimeANDROID"));

		const char * strVersion = reinterpret_cast<const char*>(g_glGetString(GL_VERSION));
		LOGI("VidExtFuncSetMode: GL_VERSION=%s", strVersion ? strVersion : "(null)");
		isGLES2 = strVersion != nullptr && strstr(strVersion, "OpenGL ES 2") != nullptr;
	}

    return M64ERR_SUCCESS;
}

extern DECLSPEC m64p_error VidExtFuncSetModeWithRate(int, int, int, int, int, int)
{
	return M64ERR_SUCCESS;
}

extern DECLSPEC m64p_error VidExtFuncSetCaption(const char *Title)
{
    return M64ERR_SUCCESS;
}

extern DECLSPEC m64p_error VidExtFuncToggleFS()
{
    return M64ERR_SUCCESS;
}

extern DECLSPEC m64p_error VidExtFuncResizeWindow(int Width, int Height)
{
    return M64ERR_SUCCESS;
}

extern DECLSPEC m64p_function VidExtFuncGLGetProc(const char* Proc)
{
    return reinterpret_cast<m64p_function>(eglGetProcAddress(Proc));
}

extern DECLSPEC m64p_error VidExtFuncGLSetAttr(m64p_GLattr Attr, int Value)
{
	std::unique_lock<std::mutex> guard(nativeWindowAccess);

    int my_index;
    switch (Attr) {
        case M64P_GL_DOUBLEBUFFER:
            my_index = FindIndex(windowAttribList, sizeof(windowAttribList), EGL_RENDER_BUFFER);
            if (Value == 0)
                windowAttribList[my_index + 1] = EGL_SINGLE_BUFFER;
            else
                windowAttribList[my_index + 1] = EGL_BACK_BUFFER;
            break;
        case M64P_GL_BUFFER_SIZE:
            my_index = FindIndex(attribList, sizeof(attribList), EGL_BUFFER_SIZE);
            attribList[my_index + 1] = Value;
            break;
        case M64P_GL_DEPTH_SIZE:
            my_index = FindIndex(attribList, sizeof(attribList), EGL_DEPTH_SIZE);
            attribList[my_index + 1] = Value;
            break;
        case M64P_GL_RED_SIZE:
            my_index = FindIndex(attribList, sizeof(attribList), EGL_RED_SIZE);
            attribList[my_index + 1] = Value;
            break;
        case M64P_GL_GREEN_SIZE:
            my_index = FindIndex(attribList, sizeof(attribList), EGL_GREEN_SIZE);
            attribList[my_index + 1] = Value;
            break;
        case M64P_GL_BLUE_SIZE:
            my_index = FindIndex(attribList, sizeof(attribList), EGL_BLUE_SIZE);
            attribList[my_index + 1] = Value;
            break;
        case M64P_GL_ALPHA_SIZE:
            my_index = FindIndex(attribList, sizeof(attribList), EGL_ALPHA_SIZE);
            attribList[my_index + 1] = Value;
            break;
        case M64P_GL_SWAP_CONTROL:
            break;
        case M64P_GL_MULTISAMPLEBUFFERS:
            my_index = FindIndex(attribList, sizeof(attribList), EGL_SAMPLE_BUFFERS);
            attribList[my_index + 1] = Value;
            break;
        case M64P_GL_MULTISAMPLESAMPLES:
            my_index = FindIndex(attribList, sizeof(attribList), EGL_SAMPLES);
            attribList[my_index + 1] = Value;
            break;
        case M64P_GL_CONTEXT_MAJOR_VERSION:
            my_index = FindIndex(contextAttribs, sizeof(contextAttribs), EGL_CONTEXT_MAJOR_VERSION_KHR);
            contextAttribs[my_index + 1]= Value;
            break;
        case M64P_GL_CONTEXT_MINOR_VERSION:
            my_index = FindIndex(contextAttribs, sizeof(contextAttribs), EGL_CONTEXT_MINOR_VERSION_KHR);
            contextAttribs[my_index + 1]= Value;
            break;
        case M64P_GL_CONTEXT_PROFILE_MASK:
            switch (Value) {
                case M64P_GL_CONTEXT_PROFILE_ES:
                    eglBindAPI(EGL_OPENGL_ES_API);
                    my_index = FindIndex(attribList, sizeof(attribList), EGL_RENDERABLE_TYPE);
                    //attribList[my_index + 1] = EGL_OPENGL_ES2_BIT;
                    attribList[my_index + 1] = EGL_OPENGL_ES3_BIT;
                    break;
                case M64P_GL_CONTEXT_PROFILE_CORE:
                case M64P_GL_CONTEXT_PROFILE_COMPATIBILITY:
                    if (eglBindAPI(EGL_OPENGL_API)) {
                        my_index = FindIndex(attribList, sizeof(attribList), EGL_RENDERABLE_TYPE);
                        attribList[my_index + 1] = EGL_OPENGL_BIT;
                    }
                    break;
            }
            break;
    }
    return M64ERR_SUCCESS;
}

extern DECLSPEC m64p_error VidExtFuncGLGetAttr(m64p_GLattr Attr, int *pValue)
{
	std::unique_lock<std::mutex> guard(nativeWindowAccess);

    int value;
    switch (Attr) {
        case M64P_GL_DOUBLEBUFFER:
            eglQueryContext(display, context, EGL_RENDER_BUFFER, &value);
            if (value == EGL_SINGLE_BUFFER)
                *pValue = 0;
            else
                *pValue = 1;
            break;
        case M64P_GL_BUFFER_SIZE:
            eglGetConfigAttrib(display, config, EGL_BUFFER_SIZE, pValue);
            break;
        case M64P_GL_DEPTH_SIZE:
            eglGetConfigAttrib(display, config, EGL_DEPTH_SIZE, pValue);
            break;
        case M64P_GL_RED_SIZE:
            eglGetConfigAttrib(display, config, EGL_RED_SIZE, pValue);
            break;
        case M64P_GL_GREEN_SIZE:
            eglGetConfigAttrib(display, config, EGL_GREEN_SIZE, pValue);
            break;
        case M64P_GL_BLUE_SIZE:
            eglGetConfigAttrib(display, config, EGL_BLUE_SIZE, pValue);
            break;
        case M64P_GL_ALPHA_SIZE:
            eglGetConfigAttrib(display, config, EGL_ALPHA_SIZE, pValue);
            break;
        case M64P_GL_SWAP_CONTROL:
            break;
        case M64P_GL_MULTISAMPLEBUFFERS:
            eglGetConfigAttrib(display, config, EGL_SAMPLE_BUFFERS, pValue);
            break;
        case M64P_GL_MULTISAMPLESAMPLES:
            eglGetConfigAttrib(display, config, EGL_SAMPLES, pValue);
            break;
        case M64P_GL_CONTEXT_MAJOR_VERSION:
            if (!isGLES2)
                g_glGetIntegerv(GL_MAJOR_VERSION, pValue);
            else
                *pValue = 2;
            break;
        case M64P_GL_CONTEXT_MINOR_VERSION:
            if (!isGLES2)
                g_glGetIntegerv(GL_MINOR_VERSION, pValue);
            else
                *pValue = 0;
            break;
        case M64P_GL_CONTEXT_PROFILE_MASK:
            eglQueryContext(display, context, EGL_CONTEXT_CLIENT_TYPE, &value);
            if (value != EGL_OPENGL_ES_API) {
                g_glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &value);
                if (value == GL_CONTEXT_CORE_PROFILE_BIT)
                    *pValue = M64P_GL_CONTEXT_PROFILE_CORE;
                else
                    *pValue = M64P_GL_CONTEXT_PROFILE_COMPATIBILITY;
            } else
                *pValue = M64P_GL_CONTEXT_PROFILE_ES;
            break;
    }
    return M64ERR_SUCCESS;
}

extern "C" DECLSPEC void registerFpsCounterCallback(void (*callback)(int))
{
	fpsCounterCallback = callback;
}

static void detachFpsThreadIfAttached()
{
	if (mJavaVM == nullptr)
		return;
	JNIEnv *env = nullptr;
	if (mJavaVM->GetEnv((void**)&env, JNI_VERSION_1_6) == JNI_OK) {
		mJavaVM->DetachCurrentThread();
	}
}

struct FpsThreadAutoDetach {
	bool attachedByBridge = false;
	~FpsThreadAutoDetach() {
		if (attachedByBridge) {
			attachedByBridge = false;
			if (detachOnQuitCore && pthread_equal(pthread_self(), attachedFpsThread))
				detachOnQuitCore = false;
			detachFpsThreadIfAttached();
		}
	}
};

static thread_local FpsThreadAutoDetach tlsFpsThreadDetach;

void FPSCounter(int fps)
{
	if (!fpsCounterCallback)
		return;

	JNIEnv *env = nullptr;
	if (mJavaVM->GetEnv((void**) &env, JNI_VERSION_1_6) != JNI_OK) {
		JavaVMAttachArgs args = { JNI_VERSION_1_6, "GLRenderThread", nullptr };
		if (mJavaVM->AttachCurrentThread(&env, &args) != JNI_OK) {
			return;
		}
		attachedFpsThread = pthread_self();
		detachOnQuitCore = true;
		tlsFpsThreadDetach.attachedByBridge = true;
	}

	fpsCounterCallback(fps);
}

extern DECLSPEC m64p_error VidExtFuncGLSwapBuf()
{
	std::unique_lock<std::mutex> guard(nativeWindowAccess);

	if (display != EGL_NO_DISPLAY)
	{
		if (detach_surface) {
			detach_surface = false;

			if (surface != EGL_NO_SURFACE && surface != fallback_pbuffer) {
				LOGI("VidExtFuncGLSwapBuf: Detaching window surface");
				eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
				eglDestroySurface(display, surface);
				surface = EGL_NO_SURFACE;
			}

			if (bound_window != nullptr) {
				ANativeWindow_release(bound_window);
				bound_window = nullptr;
			}

			// Keep EGLContext current on a tiny 16x16 pbuffer while the Activity surface is
			// detached (e.g., screen rotation or backgrounding) so GL calls remain valid.
			if (fallback_pbuffer == EGL_NO_SURFACE) {
				const EGLint pbufAttribs[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
				fallback_pbuffer = eglCreatePbufferSurface(display, config, pbufAttribs);
			}
			if (fallback_pbuffer != EGL_NO_SURFACE) {
				surface = fallback_pbuffer;
				eglMakeCurrent(display, surface, surface, context);
			}
			surfaceDetachedCv.notify_all();
		} else if (native_window != nullptr && new_surface) {
			new_surface = false;

			LOGI("VidExtFuncGLSwapBuf: New surface has been detected");

			// Unbind and destroy any previous window surface before creating a new one
			if (!eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT)) {
				LOGE("eglMakeCurrent() returned error %d", eglGetError());
				return M64ERR_INVALID_STATE;
			}

			if (surface != EGL_NO_SURFACE && surface != fallback_pbuffer) {
				eglDestroySurface(display, surface);
			}
			surface = EGL_NO_SURFACE;

			if (bound_window != nullptr) {
				ANativeWindow_release(bound_window);
				bound_window = nullptr;
			}

			if (!(surface = eglCreateWindowSurface(display, config, (EGLNativeWindowType)native_window, windowAttribList))) {
				LOGE("eglCreateWindowSurface() returned error %d", eglGetError());
				if (fallback_pbuffer != EGL_NO_SURFACE) {
					surface = fallback_pbuffer;
					eglMakeCurrent(display, surface, surface, context);
				}
				return M64ERR_INVALID_STATE;
			}

			if (!eglMakeCurrent(display, surface, surface, context)) {
				LOGE("eglMakeCurrent() returned error %d", eglGetError());
				eglDestroySurface(display, surface);
				surface = EGL_NO_SURFACE;
				return M64ERR_INVALID_STATE;
			}

			bound_window = native_window;
			ANativeWindow_acquire(bound_window);
			eglSwapInterval(display, vsync);
			oldVsync = vsync;
			resetDirectFramePacer();
		}

		if (surface != EGL_NO_SURFACE && surface != fallback_pbuffer)
		{
			const bool directPacingOn = directFramePacingEnabled.load(std::memory_order_acquire);
			const bool wantPacing = directPacingOn &&
					!directFramePacingBypassed.load(std::memory_order_acquire) &&
					pfnEglPresentationTimeANDROID != nullptr;
			const int targetSwapInterval = wantPacing ? 1 : vsync;
			if (targetSwapInterval != oldVsync) {
				eglSwapInterval(display, targetSwapInterval);
				oldVsync = targetSwapInterval;
			}

			if (!isPaused.load(std::memory_order_acquire)) {
				if (directPacerResetRequested.exchange(false, std::memory_order_acq_rel)) {
					resetDirectFramePacer();
				}
				if (wantPacing) {
					struct timespec spec;
					clock_gettime(CLOCK_MONOTONIC, &spec);
					const int64_t nowNs = static_cast<int64_t>(spec.tv_sec) * 1000000000LL + spec.tv_nsec;
					const int64_t presTimeNs = computeDirectPresentationTimeNs(nowNs);
					pfnEglPresentationTimeANDROID(display, surface, static_cast<EGLnsecsANDROID>(presTimeNs));
				} else {
					if (pacerWasActive) {
						resetDirectFramePacer();
					}
					if (directPacingOn && pfnEglPresentationTimeANDROID != nullptr) {
						struct timespec spec;
						clock_gettime(CLOCK_MONOTONIC, &spec);
						const int64_t nowNs = static_cast<int64_t>(spec.tv_sec) * 1000000000LL + spec.tv_nsec;
						pfnEglPresentationTimeANDROID(display, surface, static_cast<EGLnsecsANDROID>(nowNs - 4000LL));
					}
				}
				eglSwapBuffers(display, surface);
			}
		}
	}

	{
		std::lock_guard<std::recursive_mutex> raLock(g_ra_mutex);
		if (g_rc_client) {
			if (isPaused.load(std::memory_order_acquire))
				rc_client_idle(g_rc_client);
			else
				rc_client_do_frame(g_rc_client);
		}
	}

	if (FPSRecalcPeriod > 0) {
		frameCount++;
		if (frameCount >= FPSRecalcPeriod) {
			struct timespec spec;
			clock_gettime(CLOCK_MONOTONIC, &spec);
			int64_t currentTime = (int64_t) spec.tv_sec * 1000000000LL + spec.tv_nsec;
			if (oldTime == 0) {
				oldTime = currentTime;
				frameCount = 0;
			} else if ((currentTime - oldTime) >= 250000000LL) {
				float fFPS = ((float) frameCount / (float) (currentTime - oldTime)) * 1000000000.0f;
				FPSCounter(lround(fFPS));
				frameCount = 0;
				oldTime = currentTime;
			}
		}
	}

    return M64ERR_SUCCESS;
}

extern "C" DECLSPEC void setNativeWindow(JNIEnv* env, jobject native_surface)
{
	std::unique_lock<std::mutex> guard(nativeWindowAccess);

	LOGI("setNativeWindow: New surface has been set");

	if (native_window != nullptr) {
		ANativeWindow_release(native_window);
		native_window = nullptr;
	}

	native_window = ANativeWindow_fromSurface(env, native_surface);
	new_surface = (native_window != nullptr);
	detach_surface = false;
	surfaceWaitCancelled = false;
}

extern "C" DECLSPEC void unsetNativeWindow(void)
{
	std::unique_lock<std::mutex> guard(nativeWindowAccess);

	LOGI("unsetNativeWindow: Native window has been unset");

	if (native_window != nullptr)
	{
		ANativeWindow_release(native_window);
		native_window = nullptr;
	}
	new_surface = false;
	detach_surface = true;

	// If a live window surface is currently active and emulation is running, wait briefly
	// for the GL thread to detach it cleanly before Android destroys the SurfaceView queue.
	if (surface != EGL_NO_SURFACE && surface != fallback_pbuffer && !isPaused.load(std::memory_order_acquire)) {
		surfaceDetachedCv.wait_for(guard, std::chrono::milliseconds(150), []() {
			return !detach_surface || surface == EGL_NO_SURFACE || surface == fallback_pbuffer;
		});
	}
}

extern "C" DECLSPEC void emuDestroySurface(void)
{
	LOGI("emuDestroySurface: Deleting surface");

	std::unique_lock<std::mutex> guard(nativeWindowAccess);
	surfaceWaitCancelled = true;
	new_surface = false;
	detach_surface = true;

	if(native_window != nullptr)
	{
		ANativeWindow_release(native_window);
		native_window = nullptr;
	}

	// Only destroy the EGLSurface if it is not currently bound on another thread.
	// When called from the main thread during shutdown, VidExtFuncQuit() on the
	// emulation thread will unbind and destroy the surface safely.
	if (display != EGL_NO_DISPLAY && surface != EGL_NO_SURFACE &&
	    (context == EGL_NO_CONTEXT || eglGetCurrentContext() == context)) {
		eglWaitClient();
		eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		if (surface != fallback_pbuffer) {
			eglDestroySurface(display, surface);
		}
		surface = EGL_NO_SURFACE;
		if (fallback_pbuffer != EGL_NO_SURFACE) {
			eglDestroySurface(display, fallback_pbuffer);
			fallback_pbuffer = EGL_NO_SURFACE;
		}
		if (bound_window != nullptr) {
			ANativeWindow_release(bound_window);
			bound_window = nullptr;
		}
	}
}

extern DECLSPEC m64p_error VidExtFuncQuit()
{
	std::unique_lock<std::mutex> guard(nativeWindowAccess);

	LOGI("VidExtFuncQuit");

	if (display != EGL_NO_DISPLAY) {
		if (context != EGL_NO_CONTEXT && eglGetCurrentContext() == context) {
			eglWaitClient();
		}
		eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);

		if (surface != EGL_NO_SURFACE && surface != fallback_pbuffer) {
			eglDestroySurface(display, surface);
		}
		surface = EGL_NO_SURFACE;

		if (fallback_pbuffer != EGL_NO_SURFACE) {
			eglDestroySurface(display, fallback_pbuffer);
			fallback_pbuffer = EGL_NO_SURFACE;
		}

		if (context != EGL_NO_CONTEXT) {
			eglDestroyContext(display, context);
			context = EGL_NO_CONTEXT;
		}

		// Do not call eglTerminate() on EGL_DEFAULT_DISPLAY: the default display is
		// process-global and shared with GameSurface, PixelBuffer, and Android HWUI.
		display = EGL_NO_DISPLAY;
		eglReleaseThread();
	}

	if(bound_window != nullptr) {
		ANativeWindow_release(bound_window);
		bound_window = nullptr;
	}

	if(native_window != nullptr) {
		ANativeWindow_release(native_window);
		native_window = nullptr;
	}

	new_surface = false;
	detach_surface = false;
	isPaused.store(false, std::memory_order_release);
	oldVsync = -1;
	resetDirectFramePacer();
	directPacerResetRequested.store(false, std::memory_order_release);
	surfaceDetachedCv.notify_all();

	if (detachOnQuitCore && pthread_equal(pthread_self(), attachedFpsThread)) {
		detachOnQuitCore = false;
		tlsFpsThreadDetach.attachedByBridge = false;
		detachFpsThreadIfAttached();
	}

	return M64ERR_SUCCESS;
}

extern DECLSPEC uint32_t VidExtFuncGLGetDefaultFramebuffer(void)
{
    return 0;
}

extern DECLSPEC m64p_error VidExtFuncInitWithRenderMode(m64p_render_mode RenderMode)
{
    if (RenderMode == M64P_RENDER_VULKAN)
        return M64ERR_SUCCESS;
    return VidExtFuncInit();
}

extern DECLSPEC m64p_error VidExtFuncVKGetSurface(void** Surface, void* Instance)
{
    return M64ERR_UNSUPPORTED;
}

extern DECLSPEC m64p_error VidExtFuncVKGetInstanceExtensions(const char** Extensions[], uint32_t* NumExtensions)
{
    return M64ERR_UNSUPPORTED;
}

extern "C" DECLSPEC void FPSEnabled(int recalc)
{
    FPSRecalcPeriod = recalc;
}

extern DECLSPEC void vsyncEnabled(int enabled)
{
    //vsync = enabled;
}

extern "C" DECLSPEC void setFramePacingEnabled(int enabled)
{
    directFramePacingEnabled.store(enabled != 0, std::memory_order_release);
    directPacerResetRequested.store(true, std::memory_order_release);
}

extern "C" DECLSPEC void setFramePacingBypassed(int bypassed)
{
    directFramePacingBypassed.store(bypassed != 0, std::memory_order_release);
}

extern "C" DECLSPEC void updateVsyncInfo(int64_t vsyncTimeNs, int64_t vsyncPeriodNs)
{
    if (vsyncTimeNs <= 0 || vsyncPeriodNs <= 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(vsyncInfoMutex);
    sharedVsyncAnchorNs = vsyncTimeNs;
    sharedVsyncPeriodNs = vsyncPeriodNs;
}

extern DECLSPEC void pauseEmulator()
{
    isPaused.store(true, std::memory_order_release);
    directPacerResetRequested.store(true, std::memory_order_release);
}

extern DECLSPEC void resumeEmulator()
{
    directPacerResetRequested.store(true, std::memory_order_release);
    isPaused.store(false, std::memory_order_release);
}

extern "C" DECLSPEC void overrideAeVidExtFuncs(void)
{
	if (CoreHandle == NULL) {
		CoreHandle = dlopen("libmupen64plus-core.so", RTLD_NOW);
		if (CoreHandle != NULL) {
			CoreOverrideVidExt = (ptr_CoreOverrideVidExt) dlsym(CoreHandle, "CoreOverrideVidExt");
			DebugMemGetPointer = (ptr_DebugMemGetPointer) dlsym(CoreHandle, "DebugMemGetPointer");
		}
	}
	if (CoreOverrideVidExt != NULL) {
		CoreOverrideVidExt(&vidExtFunctions);
	}
}

void checkLibraryError(const char* message)
{
	const char* error = dlerror();
	if (error)
		LOGE("%s: %s", message, error);
}

extern "C" DECLSPEC void* loadLibrary(const char* libName)
{
	char path[256];
	sprintf(path, "lib%s.so", libName);
	void* handle = dlopen(path, RTLD_NOW);
	if (!handle)
		LOGE("Failed to load lib%s.so", libName);
	checkLibraryError(libName);

	return handle;
}

extern "C" DECLSPEC int unloadLibrary(void* handle, const char* libName)
{
	if (!handle)
		return 0;

	int code = dlclose(handle);
	if (code)
		LOGE("Failed to unload lib%s.so", libName);
	checkLibraryError(libName);
	return code;
}

extern "C" DECLSPEC int readZstdFilePrefix(const char* path, uint8_t* outBuf, int outLen)
{
	if (!path || !outBuf || outLen <= 0)
		return -1;

	FILE* fp = fopen(path, "rb");
	if (!fp)
		return -1;

	ZSTD_DStream* dstream = ZSTD_createDStream();
	if (!dstream) {
		fclose(fp);
		return -1;
	}

	size_t initResult = ZSTD_initDStream(dstream);
	if (ZSTD_isError(initResult)) {
		ZSTD_freeDStream(dstream);
		fclose(fp);
		return -1;
	}

	uint8_t inBuf[4096];
	ZSTD_outBuffer output = { outBuf, static_cast<size_t>(outLen), 0 };
	int result = -1;

	while (output.pos < output.size) {
		size_t bytesRead = fread(inBuf, 1, sizeof(inBuf), fp);
		if (bytesRead == 0)
			break;

		ZSTD_inBuffer input = { inBuf, bytesRead, 0 };
		while (input.pos < input.size && output.pos < output.size) {
			size_t ret = ZSTD_decompressStream(dstream, &output, &input);
			if (ZSTD_isError(ret)) {
				LOGE("readZstdFilePrefix: ZSTD_decompressStream error: %s", ZSTD_getErrorName(ret));
				ZSTD_freeDStream(dstream);
				fclose(fp);
				return -1;
			}
			if (ret == 0) {
				// End of frame reached
				break;
			}
		}
	}

	result = static_cast<int>(output.pos);
	ZSTD_freeDStream(dstream);
	fclose(fp);
	return result;
}
