/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-audio-android - plugin.cpp                                *
 *   Mupen64Plus homepage: http://code.google.com/p/mupen64plus/           *
 *   Copyright (C) 2015 Gilles Siberlin                                    *
 *   Copyright (C) 2007-2009 Richard Goedeken                              *
 *   Copyright (C) 2007-2008 Ebenblues                                     *
 *   Copyright (C) 2003 JttL                                               *
 *   Copyright (C) 2002 Hacktarux                                          *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.          *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>

#define M64P_PLUGIN_PROTOTYPES 1

#include "AudioHandler.h"
#include "m64p_common.h"
#include "m64p_config.h"
#include "m64p_frontend.h"
#include "m64p_plugin.h"
#include "m64p_types.h"
#include "osal_dynamiclib.h"
#include "plugin.h"

/* number of bytes per N64 stereo sample (2 channels * 16-bit PCM) */
static constexpr unsigned int kN64SampleBytes = 4;

/* local state */
static void (*l_DebugCallback)(void*, int, const char*) = nullptr;
static void* l_DebugCallContext = nullptr;
static int l_PluginInit = 0;
static m64p_handle l_ConfigAudio = nullptr;

static AUDIO_INFO l_AudioInfo{};
static int l_GameFreq = AudioHandler::defaultFreq;
static int l_SpeedFactor = 100;
static int l_VolumeLevel = 100;
static bool l_VolumeMuted = false;
static char l_VolumeString[16] = "100%";
static std::atomic<bool> l_IsUsingNetplay{false};
static std::atomic<bool> l_TimeStretchConfigured{true};

/* Core config & command function pointers */
ptr_ConfigOpenSection ConfigOpenSection = nullptr;
ptr_ConfigDeleteSection ConfigDeleteSection = nullptr;
ptr_ConfigSaveSection ConfigSaveSection = nullptr;
ptr_ConfigSetParameter ConfigSetParameter = nullptr;
ptr_ConfigGetParameter ConfigGetParameter = nullptr;
ptr_ConfigSetDefaultInt ConfigSetDefaultInt = nullptr;
ptr_ConfigSetDefaultFloat ConfigSetDefaultFloat = nullptr;
ptr_ConfigSetDefaultBool ConfigSetDefaultBool = nullptr;
ptr_ConfigSetDefaultString ConfigSetDefaultString = nullptr;
ptr_ConfigGetParamInt ConfigGetParamInt = nullptr;
ptr_ConfigGetParamFloat ConfigGetParamFloat = nullptr;
ptr_ConfigGetParamBool ConfigGetParamBool = nullptr;
ptr_ConfigGetParamString ConfigGetParamString = nullptr;
static ptr_CoreDoCommand CoreDoCommand = nullptr;

static void DebugMessage(int level, const char* message, ...) {
    if (l_DebugCallback == nullptr) {
        return;
    }

    char msgbuf[1024];
    va_list args;
    va_start(args, message);
    std::vsnprintf(msgbuf, sizeof(msgbuf), message, args);
    va_end(args);

    (*l_DebugCallback)(l_DebugCallContext, level, msgbuf);
}

static void ReadConfig() {
    if (l_ConfigAudio == nullptr) {
        return;
    }

    const bool swapChannels = ConfigGetParamBool(l_ConfigAudio, "SWAP_CHANNELS") != 0;
    const int hardwareBufferSize = ConfigGetParamInt(l_ConfigAudio, "HARDWARE_BUFFER_SIZE");
    const int audioBufferMs = ConfigGetParamInt(l_ConfigAudio, "AUDIO_BUFFER_SIZE_MS");
    const int volume = std::clamp(ConfigGetParamInt(l_ConfigAudio, "VOLUME"), 0, 100);
    const int samplingRate = ConfigGetParamInt(l_ConfigAudio, "SAMPLING_RATE");
    const int samplingType = ConfigGetParamInt(l_ConfigAudio, "SAMPLING_TYPE");
    const bool timeStretch = ConfigGetParamBool(l_ConfigAudio, "TIME_STRETCH_ENABLED") != 0;
    const int forceSles = ConfigGetParamBool(l_ConfigAudio, "FORCE_SLES");
    const bool floatingPoint = ConfigGetParamBool(l_ConfigAudio, "FLOATING_POINT") != 0;

    l_VolumeLevel = volume;
    l_TimeStretchConfigured.store(timeStretch, std::memory_order_relaxed);

    auto& handler = AudioHandler::get();
    handler.setSwapChannels(swapChannels);
    handler.setHardwareBufferSize(hardwareBufferSize);
    handler.setTargetPrimingBuffersMs(audioBufferMs);
    handler.setSamplingRateSelection(samplingRate);
    handler.setSamplingType(samplingType);
    handler.setFloatingPoint(floatingPoint);
    handler.setTimeStretchEnabled(l_IsUsingNetplay.load(std::memory_order_relaxed) || timeStretch);
    handler.setVolume(l_VolumeMuted ? 0 : volume);
    handler.forceSles(forceSles);
}

static bool isSpeedLimiterEnabled() {
    int enabled = 1;
    if (CoreDoCommand != nullptr) {
        CoreDoCommand(M64CMD_CORE_STATE_QUERY, M64CORE_SPEED_LIMITER, &enabled);
    }
    return enabled != 0;
}

/* Mupen64Plus plugin functions */
EXPORT m64p_error CALL PluginStartup(m64p_dynlib_handle CoreLibHandle, void* Context,
                                     void (*DebugCallback)(void*, int, const char*)) {
    if (l_PluginInit) {
        return M64ERR_ALREADY_INIT;
    }

    l_DebugCallback = DebugCallback;
    l_DebugCallContext = Context;
    AudioHandler::get().setLoggingFunction(Context, DebugCallback);

    auto CoreAPIVersionFunc = reinterpret_cast<ptr_CoreGetAPIVersions>(
        osal_dynlib_getproc(CoreLibHandle, "CoreGetAPIVersions"));
    if (CoreAPIVersionFunc == nullptr) {
        DebugMessage(M64MSG_ERROR, "Core emulator broken; no CoreGetAPIVersions() function found.");
        return M64ERR_INCOMPATIBLE;
    }

    int ConfigAPIVersion = 0;
    int DebugAPIVersion = 0;
    int VidextAPIVersion = 0;
    (*CoreAPIVersionFunc)(&ConfigAPIVersion, &DebugAPIVersion, &VidextAPIVersion, nullptr);
    if ((ConfigAPIVersion & 0xffff0000) != (CONFIG_API_VERSION & 0xffff0000)) {
        DebugMessage(M64MSG_ERROR,
                     "Emulator core Config API (v%i.%i.%i) incompatible with plugin (v%i.%i.%i)",
                     VERSION_PRINTF_SPLIT(ConfigAPIVersion),
                     VERSION_PRINTF_SPLIT(CONFIG_API_VERSION));
        return M64ERR_INCOMPATIBLE;
    }

    ConfigOpenSection = reinterpret_cast<ptr_ConfigOpenSection>(
        osal_dynlib_getproc(CoreLibHandle, "ConfigOpenSection"));
    ConfigDeleteSection = reinterpret_cast<ptr_ConfigDeleteSection>(
        osal_dynlib_getproc(CoreLibHandle, "ConfigDeleteSection"));
    ConfigSaveSection = reinterpret_cast<ptr_ConfigSaveSection>(
        osal_dynlib_getproc(CoreLibHandle, "ConfigSaveSection"));
    ConfigSetParameter = reinterpret_cast<ptr_ConfigSetParameter>(
        osal_dynlib_getproc(CoreLibHandle, "ConfigSetParameter"));
    ConfigGetParameter = reinterpret_cast<ptr_ConfigGetParameter>(
        osal_dynlib_getproc(CoreLibHandle, "ConfigGetParameter"));
    ConfigSetDefaultInt = reinterpret_cast<ptr_ConfigSetDefaultInt>(
        osal_dynlib_getproc(CoreLibHandle, "ConfigSetDefaultInt"));
    ConfigSetDefaultFloat = reinterpret_cast<ptr_ConfigSetDefaultFloat>(
        osal_dynlib_getproc(CoreLibHandle, "ConfigSetDefaultFloat"));
    ConfigSetDefaultBool = reinterpret_cast<ptr_ConfigSetDefaultBool>(
        osal_dynlib_getproc(CoreLibHandle, "ConfigSetDefaultBool"));
    ConfigSetDefaultString = reinterpret_cast<ptr_ConfigSetDefaultString>(
        osal_dynlib_getproc(CoreLibHandle, "ConfigSetDefaultString"));
    ConfigGetParamInt = reinterpret_cast<ptr_ConfigGetParamInt>(
        osal_dynlib_getproc(CoreLibHandle, "ConfigGetParamInt"));
    ConfigGetParamFloat = reinterpret_cast<ptr_ConfigGetParamFloat>(
        osal_dynlib_getproc(CoreLibHandle, "ConfigGetParamFloat"));
    ConfigGetParamBool = reinterpret_cast<ptr_ConfigGetParamBool>(
        osal_dynlib_getproc(CoreLibHandle, "ConfigGetParamBool"));
    ConfigGetParamString = reinterpret_cast<ptr_ConfigGetParamString>(
        osal_dynlib_getproc(CoreLibHandle, "ConfigGetParamString"));
    CoreDoCommand = reinterpret_cast<ptr_CoreDoCommand>(
        osal_dynlib_getproc(CoreLibHandle, "CoreDoCommand"));

    if (!ConfigOpenSection || !ConfigDeleteSection || !ConfigSetParameter || !ConfigGetParameter ||
        !ConfigSetDefaultInt || !ConfigSetDefaultFloat || !ConfigSetDefaultBool ||
        !ConfigSetDefaultString || !ConfigGetParamInt || !ConfigGetParamFloat ||
        !ConfigGetParamBool || !ConfigGetParamString || !CoreDoCommand) {
        return M64ERR_INCOMPATIBLE;
    }

    if (ConfigAPIVersion >= 0x020100 && !ConfigSaveSection) {
        return M64ERR_INCOMPATIBLE;
    }

    if (ConfigOpenSection("Audio-Android", &l_ConfigAudio) != M64ERR_SUCCESS) {
        DebugMessage(M64MSG_ERROR, "Couldn't open config section 'Audio-Android'");
        return M64ERR_INPUT_NOT_FOUND;
    }

    int bSaveConfig = 0;
    float fConfigParamsVersion = 0.0f;
    if (ConfigGetParameter(l_ConfigAudio, "Version", M64TYPE_FLOAT, &fConfigParamsVersion,
                           sizeof(float)) != M64ERR_SUCCESS) {
        DebugMessage(M64MSG_WARNING,
                     "No version number in 'Audio-Android' config section. Setting defaults.");
        ConfigDeleteSection("Audio-Android");
        ConfigOpenSection("Audio-Android", &l_ConfigAudio);
        bSaveConfig = 1;
    } else if (static_cast<int>(fConfigParamsVersion) != static_cast<int>(CONFIG_PARAM_VERSION)) {
        DebugMessage(M64MSG_WARNING,
                     "Incompatible version %.2f in 'Audio-Android' config section: current is %.2f. Setting defaults.",
                     fConfigParamsVersion, static_cast<float>(CONFIG_PARAM_VERSION));
        ConfigDeleteSection("Audio-Android");
        ConfigOpenSection("Audio-Android", &l_ConfigAudio);
        bSaveConfig = 1;
    } else if ((CONFIG_PARAM_VERSION - fConfigParamsVersion) >= 0.0001f) {
        float fVersion = CONFIG_PARAM_VERSION;
        ConfigSetParameter(l_ConfigAudio, "Version", M64TYPE_FLOAT, &fVersion);
        DebugMessage(M64MSG_INFO,
                     "Updating parameter set version in 'Audio-Android' config section to %.2f",
                     fVersion);
        bSaveConfig = 1;
    }

    ConfigSetDefaultFloat(l_ConfigAudio, "Version", CONFIG_PARAM_VERSION,
                          "Mupen64Plus Android Audio Plugin config parameter version number");
    ConfigSetDefaultBool(l_ConfigAudio, "SWAP_CHANNELS", 0, "Swaps left and right channels");
    ConfigSetDefaultInt(l_ConfigAudio, "HARDWARE_BUFFER_SIZE", AudioHandler::defaultHardwareBufferSize,
                        "Size of hardware buffer in samples");
    ConfigSetDefaultInt(l_ConfigAudio, "AUDIO_BUFFER_SIZE_MS", AudioHandler::defaultBufferSizeMs,
                        "Target audio buffer size in milliseconds");
    ConfigSetDefaultInt(l_ConfigAudio, "VOLUME", 100, "Desired volume (0-100)");
    ConfigSetDefaultInt(l_ConfigAudio, "SAMPLING_RATE", 0,
                        "Sampling rate in Hz (0=game original)");
    ConfigSetDefaultInt(l_ConfigAudio, "SAMPLING_TYPE", 0,
                        "Resampling mode when time stretching is disabled (0=cubic, 1=soundtouch)");
    ConfigSetDefaultBool(l_ConfigAudio, "TIME_STRETCH_ENABLED", 1,
                         "Enable adaptive rate control and time stretching to prevent crackling");
    ConfigSetDefaultBool(l_ConfigAudio, "FORCE_SLES", 0, "Force OpenSL ES audio (0=auto, 1=force)");
    ConfigSetDefaultBool(l_ConfigAudio, "FLOATING_POINT", 0,
                         "Request floating-point Oboe output stream (0=I16, 1=Float)");

    if (bSaveConfig && ConfigAPIVersion >= 0x020100) {
        ConfigSaveSection("Audio-Android");
    }

    l_PluginInit = 1;
    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginShutdown(void) {
    if (!l_PluginInit) {
        return M64ERR_NOT_INIT;
    }

    AudioHandler::get().closeAudio();
    AudioHandler::get().setLoggingFunction(nullptr, nullptr);

    l_DebugCallback = nullptr;
    l_DebugCallContext = nullptr;
    l_ConfigAudio = nullptr;
    l_GameFreq = AudioHandler::defaultFreq;
    l_SpeedFactor = 100;
    l_VolumeLevel = 100;
    l_VolumeMuted = false;
    l_IsUsingNetplay.store(false, std::memory_order_relaxed);
    l_PluginInit = 0;

    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginGetVersion(m64p_plugin_type* PluginType,
                                        int* PluginVersion,
                                        int* APIVersion,
                                        const char** PluginNamePtr,
                                        int* Capabilities) {
    if (PluginType != nullptr) {
        *PluginType = M64PLUGIN_AUDIO;
    }
    if (PluginVersion != nullptr) {
        *PluginVersion = ANDROID_AUDIO_PLUGIN_VERSION;
    }
    if (APIVersion != nullptr) {
        *APIVersion = AUDIO_PLUGIN_API_VERSION;
    }
    if (PluginNamePtr != nullptr) {
        *PluginNamePtr = "Mupen64Plus Android Audio Plugin";
    }
    if (Capabilities != nullptr) {
        *Capabilities = 0;
    }
    return M64ERR_SUCCESS;
}

/* ----------- Audio Functions ------------- */
EXPORT void CALL AiDacrateChanged(int SystemType) {
    if (!l_PluginInit) {
        return;
    }

    int freq = AudioHandler::defaultFreq;
    switch (SystemType) {
        case SYSTEM_NTSC:
            freq = 48681812 / (*l_AudioInfo.AI_DACRATE_REG + 1);
            break;
        case SYSTEM_PAL:
            freq = 49656530 / (*l_AudioInfo.AI_DACRATE_REG + 1);
            break;
        case SYSTEM_MPAL:
            freq = 48628316 / (*l_AudioInfo.AI_DACRATE_REG + 1);
            break;
        default:
            freq = AudioHandler::defaultFreq;
            break;
    }

    ReadConfig();
    l_GameFreq = freq;
    AudioHandler::get().initializeAudio(freq);
}

EXPORT void CALL AiLenChanged(void) {
    if (!l_PluginInit) {
        return;
    }

    const unsigned int lenReg = *l_AudioInfo.AI_LEN_REG;
    if (lenReg < kN64SampleBytes) {
        return;
    }

    const unsigned char* inputAudio =
        l_AudioInfo.RDRAM + (*l_AudioInfo.AI_DRAM_ADDR_REG & 0xFFFFFF);
    const int frames = static_cast<int>(lenReg / kN64SampleBytes);

    auto& handler = AudioHandler::get();
    handler.pushData(reinterpret_cast<const int16_t*>(inputAudio), frames);

    const bool coreLimiterEnabled =
        l_IsUsingNetplay.load(std::memory_order_relaxed) || isSpeedLimiterEnabled();
    if (!coreLimiterEnabled) {
        handler.paceEmulator(frames, l_GameFreq, l_SpeedFactor);
    } else {
        handler.resetPacingState();
    }
}

EXPORT int CALL InitiateAudio(AUDIO_INFO Audio_Info) {
    if (!l_PluginInit) {
        return 0;
    }
    l_AudioInfo = Audio_Info;
    return 1;
}

EXPORT int CALL RomOpen(void) {
    if (!l_PluginInit) {
        return 0;
    }

    l_GameFreq = AudioHandler::defaultFreq;
    l_SpeedFactor = 100;
    l_VolumeMuted = false;

    auto& handler = AudioHandler::get();
    handler.resetPacingState();
    handler.setSpeedFactor(l_SpeedFactor);
    ReadConfig();
    handler.initializeAudio(l_GameFreq);

    return 1;
}

EXPORT void CALL RomClosed(void) {
    if (!l_PluginInit) {
        return;
    }

    DebugMessage(M64MSG_VERBOSE, "Cleaning up Android sound plugin...");

    AudioHandler::get().closeAudio();
    l_GameFreq = AudioHandler::defaultFreq;
    l_SpeedFactor = 100;
    l_VolumeMuted = false;
    l_IsUsingNetplay.store(false, std::memory_order_relaxed);
}

EXPORT void CALL ProcessAList(void) {
}

EXPORT void CALL SetSpeedFactor(int percentage) {
    if (!l_PluginInit) {
        return;
    }
    if (percentage >= 10 && percentage <= 300) {
        l_SpeedFactor = percentage;
        AudioHandler::get().setSpeedFactor(l_SpeedFactor);
    }
}

EXPORT void CALL VolumeMute(void) {
    if (!l_PluginInit) {
        return;
    }
    l_VolumeMuted = !l_VolumeMuted;
    AudioHandler::get().setVolume(l_VolumeMuted ? 0 : l_VolumeLevel);
}

EXPORT void CALL VolumeUp(void) {
    if (!l_PluginInit) {
        return;
    }
    l_VolumeMuted = false;
    l_VolumeLevel = std::clamp(l_VolumeLevel + 5, 0, 100);
    AudioHandler::get().setVolume(l_VolumeLevel);
}

EXPORT void CALL VolumeDown(void) {
    if (!l_PluginInit) {
        return;
    }
    l_VolumeMuted = false;
    l_VolumeLevel = std::clamp(l_VolumeLevel - 5, 0, 100);
    AudioHandler::get().setVolume(l_VolumeLevel);
}

EXPORT int CALL VolumeGetLevel(void) {
    return l_VolumeMuted ? 0 : l_VolumeLevel;
}

EXPORT void CALL VolumeSetLevel(int level) {
    if (!l_PluginInit) {
        return;
    }
    l_VolumeMuted = false;
    l_VolumeLevel = std::clamp(level, 0, 100);
    AudioHandler::get().setVolume(l_VolumeLevel);
}

EXPORT const char* CALL VolumeGetString(void) {
    if (l_VolumeMuted) {
        return "Mute";
    }
    std::snprintf(l_VolumeString, sizeof(l_VolumeString), "%d%%", l_VolumeLevel);
    return l_VolumeString;
}

/* ----------- Android Frontend JNA Exports ------------- */
extern "C" EXPORT void CALL pauseEmulator(void) {
    if (!l_PluginInit) {
        return;
    }
    AudioHandler::get().pausePlayback();
}

extern "C" EXPORT void CALL resumeEmulator(void) {
    if (!l_PluginInit) {
        return;
    }
    AudioHandler::get().resumePlayback();
}

extern "C" EXPORT void CALL setVolume(int volume) {
    if (!l_PluginInit) {
        return;
    }
    l_VolumeMuted = false;
    l_VolumeLevel = std::clamp(volume, 0, 100);
    AudioHandler::get().setVolume(l_VolumeLevel);
}

extern "C" EXPORT void CALL usingNetplay(int netplay) {
    if (!l_PluginInit) {
        return;
    }
    const bool netplayEnabled = (netplay != 0);
    l_IsUsingNetplay.store(netplayEnabled, std::memory_order_relaxed);
    // Always force adaptive rate control / time stretching when using Netplay
    AudioHandler::get().setTimeStretchEnabled(
        netplayEnabled || l_TimeStretchConfigured.load(std::memory_order_relaxed));
}
