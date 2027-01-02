/*
 * Mupen64PlusAE, an N64 emulator for the Android platform
 * 
 * Copyright (C) 2013 Paul Lamb
 * 
 * This file is part of Mupen64PlusAE.
 * 
 * Mupen64PlusAE is free software: you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 * 
 * Mupen64PlusAE is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License along with Mupen64PlusAE. If
 * not, see <http://www.gnu.org/licenses/>.
 * 
 * Authors: fzurita
 */
package paulscode.android.mupen64plusae.jni;

import android.app.ForegroundServiceStartNotAllowedException;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.graphics.drawable.BitmapDrawable;
import android.net.Uri;
import android.os.Binder;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.IBinder;
import android.os.Looper;
import android.os.Message;
import android.os.Process;
import android.os.Vibrator;
import android.text.TextUtils;
import android.util.Log;
import android.util.SparseArray;
import android.view.Surface;

import androidx.annotation.NonNull;
import androidx.core.app.NotificationCompat;
import androidx.core.content.ContextCompat;
import androidx.documentfile.provider.DocumentFile;

import paulscode.android.mupen64plusae.R;

import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.net.InetAddress;
import java.util.ArrayList;

import paulscode.android.mupen64plusae.ActivityHelper;
import paulscode.android.mupen64plusae.cheat.CheatUtils;
import paulscode.android.mupen64plusae.jni.RetroAchievementsManager;
import paulscode.android.mupen64plusae.game.GameActivity;
import paulscode.android.mupen64plusae.game.GameDataManager;
import paulscode.android.mupen64plusae.game.ShaderLoader;
import paulscode.android.mupen64plusae.persistent.AppData;
import paulscode.android.mupen64plusae.persistent.GamePrefs;
import paulscode.android.mupen64plusae.persistent.GlobalPrefs;
import paulscode.android.mupen64plusae.jni.RetroAchievementsManager;
import paulscode.android.mupen64plusae.util.CountryCode;
import paulscode.android.mupen64plusae.util.FileUtil;
import paulscode.android.mupen64plusae.util.PixelBuffer;
import paulscode.android.mupen64plusae.util.RomHeader;

@SuppressWarnings({"unused", "RedundantSuppression"})
public class CoreService extends Service implements CoreInterface.OnFpsChangedListener, RaphnetControllerHandler.DeviceReadyListener {

    interface CoreServiceListener
    {
        /**
         * Called on failure with an error code
         * @param errorCode Error number
         */
        void onFailure(int errorCode);

        /**
         * Called once emulation has stopped
         */
        void onFinish();

        /**
         * Called when the service has been started
         */
        void onCoreServiceStarted();

        /**
         * Called when we are ready for netplay
         */
        void onNetplayReady();

        /**
         * Called when connecting/registering to a netplay server fails
         */
        void onNetplayConnectFailed();

        /**
         * Called when the service has been destroyed
         */
        void onCoreServiceDestroyed();

        /**
         * Called when the frame rate has changed.
         *
         * @param newValue The new FPS value.
         */
        void onFpsChanged( int newValue );
    }

    interface LoadingDataListener
    {
        /**
         * Called on when ROM extraction starts
         */
        void loadingStarted();

        /**
         * Called on when ROM extraction finishes
         */
        void loadingFinished();
    }
    
    private static final String TAG = "CoreService";

    public static final String COMPLETE_EXTENSION = "complete";
    public static final String SERVICE_EVENT = "M64P_SERVICE_EVENT";
    public static final String SERVICE_RESUME = "M64P_SERVICE_RESUME";
    public static final String SERVICE_QUIT = "M64P_SERVICE_QUIT";
    public static final String ACTION_STOP = "M64P_CORE_SERVICE_STOP";
    public static final String ACTION_FORCE_EXIT = "M64P_CORE_SERVICE_FORCE_EXIT";
    final static String NOTIFICATION_CHANNEL_ID = "CoreServiceChannel";
    final static String NOTIFICATION_CHANNEL_ID_V2 = "CoreServiceChannelV2";


    // Slot info - used internally
    private static final int NUM_SLOTS = 10;

    // Startup info - used internally
    private String mRomGoodName = null;
    private String mRomDisplayName = null;
    private String mRomPath = null;
    private String mZipPath = null;
    private ArrayList<CheatUtils.Cheat> mCheats = null;
    private boolean mIsRestarting = false;
    private boolean mUseRaphnetDevicesIfAvailable = false;
    private volatile boolean mIsRunning = false;
    private volatile boolean mCoreStarted = false;
    private volatile boolean mServiceHandlerStarted = false;
    private volatile boolean mIsPaused = false;
    private String mArtPath = null;
    private String mRomMd5 = null;
    private String mRomCrc = null;
    private String mRomHeaderName = null;
    private byte mRomCountryCode = 0;
    private int mVideoRenderWidth = 0;
    private int mVideoRenderHeight = 0;
    private boolean mDirectSurfaceMode = false;
    private Surface mCurrentDirectSurface = null;
    private PixelBuffer mPixelBuffer = null;

    private final Object mWaitForNetPlay = new Object();
    private final Object mNetplayConnectLock = new Object();
    private boolean mNetplayReady = false;
    private boolean mNetplayConnecting = false;
    private boolean mUsingNetplay = false;
    private volatile boolean mNetplayInitSuccess = false;
    private String netplayVideoPlugin;
    private String netplayRspPlugin;

    //Service attributes
    private int mStartId;
    private HandlerThread mHandlerThread = null;
    private ServiceHandler mServiceHandler;
    private volatile boolean mIsShuttingDown = false;
    private volatile boolean mIsForeground = false;

    private static final java.util.concurrent.atomic.AtomicBoolean sIsServiceRunning =
            new java.util.concurrent.atomic.AtomicBoolean(false);
    private static final java.util.concurrent.atomic.AtomicBoolean sIsCoreActive =
            new java.util.concurrent.atomic.AtomicBoolean(false);
    private static final java.util.concurrent.CopyOnWriteArrayList<Runnable> sIdleListeners =
            new java.util.concurrent.CopyOnWriteArrayList<>();

    public static boolean isServiceRunning() {
        return sIsServiceRunning.get();
    }

    public static boolean isBusy() {
        return sIsServiceRunning.get() || sIsCoreActive.get();
    }

    public static void addIdleListener(Runnable listener) {
        if (listener != null) {
            sIdleListeners.addIfAbsent(listener);
            if (!isBusy()) {
                notifyIdleListeners();
            }
        }
    }

    public static void removeIdleListener(Runnable listener) {
        if (listener != null) {
            sIdleListeners.remove(listener);
        }
    }

    private static void notifyIdleListeners() {
        if (!isBusy()) {
            for (Runnable listener : sIdleListeners) {
                listener.run();
            }
        }
    }

    public static void requestForceExit(Context context) {
        Intent intent = new Intent(context, CoreService.class);
        intent.setAction(ACTION_FORCE_EXIT);
        try {
            context.startService(intent);
        } catch (IllegalStateException e) {
            Log.w(TAG, "Unable to deliver force exit to CoreService; killing process directly", e);
            Process.killProcess(Process.myPid());
            System.exit(0);
        }
    }

    private final ArrayList<CoreInterface.OnStateCallbackListener> mOwnedStateListeners = new ArrayList<>();
    private CoreInterface.OnStateCallbackListener mPendingAutoSaveListener = null;
    private volatile boolean mPausePendingAfterSave = false;

    private enum AutoSaveAction {
        NONE,
        PAUSE_ON_FINISH,
        SHUTDOWN_ON_FINISH
    }

    private final Runnable mPauseFallbackRunnable = () -> {
        if (mPausePendingAfterSave && !mIsShuttingDown) {
            Log.w(TAG, "Background autosave timed out; pausing emulator");
            mPausePendingAfterSave = false;
            pauseEmulator();
        }
    };

    private final IBinder mBinder = new LocalBinder();
    private volatile CoreServiceListener mListener = null;
    private volatile LoadingDataListener mLoadingDataListener = null;
    private RaphnetControllerHandler mRaphnetHandler = null;
    private AppData mAppData = null;
    private GlobalPrefs mGlobalPrefs = null;
    private GamePrefs mGamePrefs = null;

    private GameDataManager mGameDataManager = null;

    private static final CoreInterface mCoreInterface = new CoreInterface();

    /**
     * Last time we received an FPS changed callback. This is used to determine if the core
     * is locked up since these won't happen if it is.
     */
    private volatile long mLastFpsChangedTime;
    private final Handler mFpsCangedHandler = new Handler(Looper.getMainLooper());
    private final Handler mPeriodicActionHandler = new Handler(Looper.getMainLooper());
    private final Handler mShutdownHandler = new Handler(Looper.getMainLooper());

    final static int ONGOING_NOTIFICATION_ID = 1;

    // Our handler for received Intents. This will be called whenever an Intent
    // with an action named "SERVICE_EVENT" is broadcasted.
    private final BroadcastReceiver mMessageReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            // Get extra data included in the Intent
            boolean resumeMessage = intent.getBooleanExtra(SERVICE_RESUME, false);
            boolean quitMessage = intent.getBooleanExtra(SERVICE_QUIT, false);

            if (!mIsShuttingDown) {
                if (resumeMessage && mIsRunning) {
                    ActivityHelper.startGameActivity( getBaseContext(), mRomPath, mZipPath, mRomMd5, mRomCrc,
                            mRomHeaderName, mRomCountryCode, mArtPath, mRomGoodName, mRomDisplayName, mIsRestarting);
                }

                if (quitMessage) {

                    //Stop the service gracefully
                    shutdownEmulator();
                }
            }
        }
    };

    boolean isRunning()
    {
        return mIsRunning;
    }

    boolean isCoreStarted()
    {
        return mCoreStarted;
    }

    boolean isShuttingDown()
    {
        return mIsShuttingDown;
    }

    void shutdownEmulator()
    {
        if (!mIsShuttingDown) {
            mIsShuttingDown = true;
            if (mServiceHandlerStarted) {
                updateNotification();
            }
        }

        synchronized (mWaitForNetPlay) {
            mNetplayReady = true;
            mWaitForNetPlay.notifyAll();
        }

        if (!mServiceHandlerStarted) {
            // Core thread hasn't started yet (e.g., waiting on Raphnet USB permission)
            mIsRunning = false;
            CoreServiceListener finishListener = mListener;
            mListener = null;
            if (finishListener != null) {
                finishListener.onFinish();
            }
            mIsShuttingDown = false;
            exitGracefully();
            return;
        }

        mLastFpsChangedTime = System.currentTimeMillis() / 1000L;
        tryShutdown();
    }

    private void tryShutdown()
    {
        mFpsCangedHandler.removeCallbacks(mLastFpsChangedChecker);
        mFpsCangedHandler.postDelayed(mLastFpsChangedChecker, 500);

        if (!mIsShuttingDown) {
            mIsShuttingDown = true;
            updateNotification();
        }

        // Tell the core to quit
        mCoreInterface.emuStop();
    }

    void resumeEmulator()
    {
        Log.e(TAG, "resume emulator");

        if(!mIsShuttingDown)
        {
            Log.e(TAG, "Actually resume emulator");

            mPausePendingAfterSave = false;
            mShutdownHandler.removeCallbacks(mPauseFallbackRunnable);
            mIsPaused = false;
            mCoreInterface.emuResume();

            updateNotification();
        }
    }

    void autoSaveAndPause()
    {
        if (mIsShuttingDown || mUsingNetplay || !mCoreStarted || mGameDataManager == null) {
            pauseEmulator();
            return;
        }
        autoSaveState(AutoSaveAction.PAUSE_ON_FINISH);
    }

    void autoSaveState(final boolean shutdownOnFinish)
    {
        autoSaveState(shutdownOnFinish ? AutoSaveAction.SHUTDOWN_ON_FINISH : AutoSaveAction.NONE);
    }

    private void autoSaveState(final AutoSaveAction action)
    {
        if (mGameDataManager == null) {
            if (action == AutoSaveAction.SHUTDOWN_ON_FINISH) {
                shutdownEmulator();
            } else if (action == AutoSaveAction.PAUSE_ON_FINISH) {
                pauseEmulator();
            }
            return;
        }

        final String latestSave = mGameDataManager.getAutoSaveFileName();

        // Auto-save in case device doesn't resume properly (e.g. OS kills process, battery dies, etc.)
        Log.i(TAG, "Saving file: " + latestSave);

        mShutdownHandler.removeCallbacks(mPauseFallbackRunnable);

        if (action == AutoSaveAction.SHUTDOWN_ON_FINISH)
        {
            mPausePendingAfterSave = false;
            mLastFpsChangedTime = System.currentTimeMillis() / 1000L;
            mFpsCangedHandler.removeCallbacks(mLastFpsChangedChecker);
            // Allow autosave time to complete cleanly before watchdog forces emuStop()
            mFpsCangedHandler.postDelayed(mLastFpsChangedChecker, 3000);

            mIsShuttingDown = true;
            updateNotification();

            mCoreInterface.setVolume(0);

            Log.e(TAG, "Autosave started");
        }
        else if (action == AutoSaveAction.PAUSE_ON_FINISH)
        {
            mPausePendingAfterSave = true;
            mCoreInterface.pauseAudio();
            mShutdownHandler.postDelayed(mPauseFallbackRunnable, 2000);
        }

        CoreInterface.OnStateCallbackListener saveComplete = new CoreInterface.OnStateCallbackListener() {
            @Override
            public void onStateCallback(int paramChanged, int newValue) {
                if (paramChanged == CoreTypes.m64p_core_param.M64CORE_STATE_SAVECOMPLETE.ordinal()) {
                    Log.e(TAG, "Save completed: " + latestSave);

                    // newValue == 1 indicates success; also verify the file exists before creating marker
                    if (newValue == 1 && new File(latestSave).exists()) {
                        try {
                            if (!new File(latestSave + "." + COMPLETE_EXTENSION).createNewFile()) {
                                Log.e(TAG, "Unable to save file due to file write failure: " + latestSave);
                            }
                        } catch (IOException e) {
                            Log.e(TAG, "Unable to save file due to file write failure: " + latestSave);
                        }
                    } else {
                        Log.e(TAG, "Unable to save file due to bad return: " + latestSave);
                    }

                    mCoreInterface.removeOnStateCallbackListener(this);
                    synchronized (mOwnedStateListeners) {
                        mOwnedStateListeners.remove(this);
                        if (mPendingAutoSaveListener == this) {
                            mPendingAutoSaveListener = null;
                        }
                    }

                    // Don't do this on the same thread since the core doesn't like to be called
                    // back to again on a callback
                    mShutdownHandler.post(() -> {
                        if (action == AutoSaveAction.SHUTDOWN_ON_FINISH) {
                            shutdownEmulator();
                        } else if (action == AutoSaveAction.PAUSE_ON_FINISH) {
                            mShutdownHandler.removeCallbacks(mPauseFallbackRunnable);
                            if (mPausePendingAfterSave && !mIsShuttingDown) {
                                mPausePendingAfterSave = false;
                                pauseEmulator();
                            }
                        }
                    });

                } else {
                    Log.i(TAG, "Param changed = " + paramChanged + " value = " + newValue);
                }
            }
        };

        synchronized (mOwnedStateListeners) {
            if (mPendingAutoSaveListener != null) {
                mCoreInterface.removeOnStateCallbackListener(mPendingAutoSaveListener);
                mOwnedStateListeners.remove(mPendingAutoSaveListener);
            }
            mPendingAutoSaveListener = saveComplete;
            mOwnedStateListeners.add(saveComplete);
        }
        mCoreInterface.addOnStateCallbackListener(saveComplete);

        RetroAchievementsManager.saveProgress(latestSave);
        mCoreInterface.emuSaveFile( latestSave );

        // Mupen64Plus only processes M64CMD_STATE_SAVE inside the running R4300 loop.
        // Wake a paused core (keeping audio muted/paused) so autosaves complete promptly
        // instead of stalling until resume or the shutdown watchdog.
        if ((action == AutoSaveAction.SHUTDOWN_ON_FINISH || action == AutoSaveAction.PAUSE_ON_FINISH) && mIsPaused) {
            mIsPaused = false;
            mCoreInterface.emuResumeCoreOnly();
        }
    }

    void saveState(String filename)
    {
        File currentSaveStateFile = new File( mGamePrefs.getUserSaveDir() + "/" + filename );
        String path = currentSaveStateFile.getAbsolutePath();
        RetroAchievementsManager.saveProgress(path);
        mCoreInterface.emuSaveFile( path );
    }

    void pauseEmulator()
    {
        if (!mUsingNetplay) {
            mIsPaused = true;
            mCoreInterface.emuPause();

            updateNotification();
        }
    }

    void togglePause()
    {
        if (!mUsingNetplay) {
            CoreTypes.m64p_emu_state state = mCoreInterface.emuGetState();
            if (state == CoreTypes.m64p_emu_state.M64EMU_PAUSED) {
                mIsPaused = false;
                mCoreInterface.emuResume();
            } else if (state == CoreTypes.m64p_emu_state.M64EMU_RUNNING) {
                mIsPaused = true;
                mCoreInterface.emuPause();
            }

            updateNotification();
        }
    }

    boolean isPaused()
    {
        return mIsPaused;
    }

    void toggleFramelimiter()
    {
        if (!mUsingNetplay) {
            boolean state = mCoreInterface.emuGetFramelimiter();
            mCoreInterface.emuSetFramelimiter( !state );
        }
    }

    boolean getFramelimiter()
    {
        return mCoreInterface.emuGetFramelimiter();
    }

    void setSlot(int value)
    {
        int slot = value % NUM_SLOTS;
        mCoreInterface.emuSetSlot( slot );
    }

    int getSlot()
    {
        return mCoreInterface.emuGetSlot();
    }

    int getSlotQuantity()
    {
        return NUM_SLOTS;
    }

    private String getSlotProgressPath()
    {
        String baseDir = mGlobalPrefs.useFlatGameDataPath
                ? mGamePrefs.getGameDataDir()
                : mGamePrefs.getUserSaveDir();
        return baseDir + "/slot" + mCoreInterface.emuGetSlot();
    }

    void saveSlot()
    {
        RetroAchievementsManager.saveProgress(getSlotProgressPath());
        mCoreInterface.emuSaveSlot();
    }

    void loadSlot()
    {
        RetroAchievementsManager.loadProgress(getSlotProgressPath());
        mCoreInterface.emuLoadSlot();
    }

    void loadState(File file)
    {
        RetroAchievementsManager.loadProgress(file.getAbsolutePath());
        mCoreInterface.emuLoadFile( file.getAbsolutePath() );
    }

    void screenshot()
    {
        mCoreInterface.emuScreenshot();
    }

    void setCustomSpeed(int value)
    {
        mCoreInterface.emuSetSpeed( value );
    }

    void updateControllerConfig(int player, boolean plugged, CoreTypes.PakType pakType)
    {
        if (!mUseRaphnetDevicesIfAvailable)
        {
            NativeInput.setConfig( player, plugged, pakType.ordinal() );
        }
    }

    void advanceFrame()
    {
        mCoreInterface.emuAdvanceFrame();
    }

    void emuGameShark(boolean pressed)
    {
        mCoreInterface.emuGameShark(pressed);
    }

    void setControllerState( int controllerNum, boolean[] buttons, double axisX, double axisY, boolean isDigital )
    {
        if (!mUseRaphnetDevicesIfAvailable) {
            NativeInput.setState( controllerNum, buttons, axisX, axisY, isDigital );
        }
    }

    void registerVibrator( int player, Vibrator vibrator )
    {
        if (!mUseRaphnetDevicesIfAvailable) {
            NativeInput.registerVibrator( player, vibrator );
        }
    }

    void restart()
    {
        mCoreInterface.emuReset();
    }

    void connectForNetplay(int regId, int player, String videoPlugin, String rspPlugin, InetAddress address, int port) {
        synchronized (mWaitForNetPlay) {
            netplayVideoPlugin = videoPlugin;
            netplayRspPlugin = rspPlugin;
            mNetplayConnecting = true;
        }

        Thread connectThread = new Thread(() -> {
            boolean initSuccess = false;
            try {
                synchronized (mNetplayConnectLock) {
                    if (mIsShuttingDown) {
                        return;
                    }
                    if (mNetplayInitSuccess) {
                        mCoreInterface.closeNetplay();
                        mNetplayInitSuccess = false;
                    }
                    String host = address != null ? address.getHostAddress() : null;
                    initSuccess = host != null && mCoreInterface.netplayInit(host, port);

                    if (initSuccess) {
                        if (!mCoreInterface.netplaySetController(player, regId)) {
                            Log.e(TAG, "Netplay player registration failed for player=" + player + " regId=" + regId);
                            mCoreInterface.closeNetplay();
                            initSuccess = false;
                        }
                    }

                    mNetplayInitSuccess = initSuccess;

                    if (!initSuccess) {
                        Log.e(TAG, "Netplay init unsuccessful host=" + host + " port=" + port);
                    }
                }
            } finally {
                synchronized (mWaitForNetPlay) {
                    mNetplayConnecting = false;
                    mWaitForNetPlay.notifyAll();
                }
                if (!initSuccess && !mIsShuttingDown) {
                    CoreServiceListener listener = mListener;
                    if (listener != null) {
                        listener.onNetplayConnectFailed();
                    }
                }
            }
        });
        connectThread.setDaemon(true);
        connectThread.start();
    }

    private static boolean isLleVideoPlugin(String pluginLib) {
        if (pluginLib == null) {
            return false;
        }
        String lower = pluginLib.toLowerCase(java.util.Locale.US);
        return lower.contains("angrylion") || lower.contains("parallel");
    }

    private boolean attachNetplayVideoAndRspPlugins(String requestedVideoPlugin, String requestedRspPlugin) {
        String effectiveVideo = requestedVideoPlugin;
        String effectiveRsp = requestedRspPlugin;

        if ("mupen64plus-video-glide64mk2-egl".equals(effectiveVideo) && !AppData.doesSupportFullGL()) {
            Log.w(TAG, "Device does not support full GL; mapping glide64mk2-egl to glide64mk2 for netplay");
            effectiveVideo = AppData.VideoPlugin.GLIDE64MK2.getPluginLib();
        }

        int successCode = CoreTypes.m64p_error.M64ERR_SUCCESS.ordinal();
        int gfxResult = mCoreInterface.coreAttachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_GFX, effectiveVideo, true);
        if (gfxResult != successCode) {
            Log.e(TAG, "Failed to attach host netplay video plugin '" + effectiveVideo + "' (err=" + gfxResult + "); attempting fallback");
            String localVideo = mGamePrefs.videoPluginLib.getPluginLib();
            if (!localVideo.equals(effectiveVideo)) {
                gfxResult = mCoreInterface.coreAttachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_GFX, localVideo, true);
                if (gfxResult == successCode) {
                    effectiveVideo = localVideo;
                }
            }
            if (gfxResult != successCode) {
                String gliden64 = AppData.VideoPlugin.GLIDEN64.getPluginLib();
                if (!gliden64.equals(effectiveVideo)) {
                    gfxResult = mCoreInterface.coreAttachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_GFX, gliden64, true);
                    if (gfxResult == successCode) {
                        effectiveVideo = gliden64;
                    }
                }
            }
            if (gfxResult != successCode) {
                Log.e(TAG, "All netplay video plugin attach attempts failed");
                return false;
            }
        }

        boolean useHleDisplayLists = !isLleVideoPlugin(effectiveVideo);

        // Keep RSP compatible with the effective video plugin (LLE vs HLE)
        if (useHleDisplayLists && "mupen64plus-rsp-parallel".equals(effectiveRsp)) {
            Log.w(TAG, "Switching RSP from rsp-parallel to rsp-hle to match HLE video plugin " + effectiveVideo);
            effectiveRsp = AppData.RspPlugin.HLE.getPluginLib();
        } else if (!useHleDisplayLists && "mupen64plus-rsp-hle".equals(effectiveRsp)) {
            Log.w(TAG, "Switching RSP from rsp-hle to rsp-parallel to match LLE video plugin " + effectiveVideo);
            effectiveRsp = AppData.RspPlugin.PARALLEL.getPluginLib();
        }

        // Sync rsp-cxd4 DisplayListToGraphicsPlugin to match host/effective video plugin (HLE vs LLE)
        // since both CXD4_HLE and CXD4_LLE share the same library name ("mupen64plus-rsp-cxd4").
        mCoreInterface.setConfigBool("rsp-cxd4", "DisplayListToGraphicsPlugin", useHleDisplayLists);

        mCoreInterface.coreAttachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_AUDIO, mGamePrefs.audioPluginLib.getPluginLib(), true);

        int rspResult = mCoreInterface.coreAttachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_RSP, effectiveRsp, false);
        if (rspResult != successCode) {
            String fallbackRsp = useHleDisplayLists
                    ? AppData.RspPlugin.HLE.getPluginLib()
                    : AppData.RspPlugin.CXD4_LLE.getPluginLib();
            Log.e(TAG, "Failed to attach netplay RSP plugin '" + effectiveRsp + "' (err=" + rspResult + "); falling back to " + fallbackRsp);
            rspResult = mCoreInterface.coreAttachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_RSP, fallbackRsp, false);
            if (rspResult != successCode) {
                return false;
            }
        }
        return true;
    }

    void startNetplay() {
        synchronized (mWaitForNetPlay) {
            mNetplayReady = true;
            mWaitForNetPlay.notifyAll();
        }
    }

    CoreTypes.m64p_emu_state getState()
    {
        return mCoreInterface.emuGetState();
    }

    PixelBuffer.SurfaceTextureWithSize getSurfaceTexture() {
        return mPixelBuffer != null ? mPixelBuffer.getSurfaceTexture() : null;
    }

    void setDirectSurface(Surface surface) {
        if (surface != null && surface != mCurrentDirectSurface) {
            mCurrentDirectSurface = surface;
            setSurface(surface);
        }
    }

    void unsetDirectSurface() {
        if (mCurrentDirectSurface != null) {
            mCurrentDirectSurface = null;
            unsetSurface();
        }
    }

    boolean isFramePacingBypassed() {
        return mCoreInterface != null && mCoreInterface.isFramePacingBypassed();
    }

    void updateVsyncInfo(long vsyncTimeNs, long vsyncPeriodNs) {
        if (mCoreInterface != null) {
            mCoreInterface.updateVsyncInfo(vsyncTimeNs, vsyncPeriodNs);
        }
    }

    private void setSurface(Surface surface)
    {
        mCoreInterface.setNativeWindow(surface);
    }

    private void unsetSurface()
    {
        mCoreInterface.unsetNativeWindow();
    }

    private void destroySurface()
    {
        mCoreInterface.emuDestroySurface();
    }

    /**
     * Class used for the client Binder.  Because we know this service always
     * runs in the same process as its clients, we don't need to deal with IPC.
     */
    class LocalBinder extends Binder {
        public CoreService getService() {
            // Return this instance of CoreService so clients can call public methods
            return CoreService.this;
        }
    }

    // Handler that receives messages from the thread
    private final class ServiceHandler extends Handler {
        ServiceHandler(Looper looper) {
            super(looper);
        }

        @Override
        public void handleMessage(@NonNull Message msg)
        {
            sIsCoreActive.set(true);
            try {
                runCoreSession();
            } finally {
                sIsCoreActive.set(false);
                notifyIdleListeners();
            }
        }

        private void runCoreSession()
        {
            // Only increase priority if we have more than one processor. The call to check the number of
            // processors is only available in API level 17
            if(Runtime.getRuntime().availableProcessors() > 1 && mGlobalPrefs.useHighPriorityThread) {
                android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_AUDIO);
                Log.i(TAG, "Using high priority mode");
            }

            if (!mUseRaphnetDevicesIfAvailable) {
                NativeInput.init();
                NativeInput.setConfig( 0, mGamePrefs.isPlugged[0], mGamePrefs.getPakType(1).ordinal() );
                NativeInput.setConfig( 1, mGamePrefs.isPlugged[1], mGamePrefs.getPakType(2).ordinal() );
                NativeInput.setConfig( 2, mGamePrefs.isPlugged[2], mGamePrefs.getPakType(3).ordinal() );
                NativeInput.setConfig( 3, mGamePrefs.isPlugged[3], mGamePrefs.getPakType(4).ordinal() );
            }

            String workingDir = getApplicationContext().getCacheDir().getAbsolutePath() + "/" + AppData.CORE_WORKING_DIR_NAME;

            LoadingDataListener loadingListener = mLoadingDataListener;
            if (loadingListener != null) loadingListener.loadingStarted();

            // Clean up the working directory
            FileUtil.deleteFolder(new File(workingDir));

            // Cleanup previously dumped textures
            FileUtil.deleteFolder(new File(mGlobalPrefs.textureDumpDir));

            // Copy game data from external storage
            boolean hadInternalGameDataBeforeSync = false;
            if (mGlobalPrefs.useExternalStorge) {
                hadInternalGameDataBeforeSync = hasInternalGameData();
                copyGameContentsFromSdCard();
            }

            FileUtil.makeDirs(workingDir);
            mCoreInterface.setWorkingPath(workingDir);
            FileUtil.makeDirs(mGlobalPrefs.textureDumpDir);

            SparseArray<String> gbRomPaths = new SparseArray<>(4);
            SparseArray<String> gbRamPaths = new SparseArray<>(4);

            for (int player = 1; player < 5; ++player) {
                gbRomPaths.put(player, mGamePrefs.getTransferPakRom(player));
                gbRamPaths.put(player, mGamePrefs.getTransferPakRam(player));
            }

            mCoreInterface.setGbRomPath(getApplicationContext(), gbRomPaths);
            mCoreInterface.setGbRamPath(getApplicationContext(), gbRamPaths);

            boolean isNdd = false;
            boolean isRom = false;
            // First check to see if it's a disk or a ROM
            if (TextUtils.isEmpty(mZipPath)) {
                RomHeader header = new RomHeader(getApplicationContext(), Uri.parse(mRomPath));
                isNdd = header.isNdd;
            } else {
                RomHeader header = new RomHeader(getApplicationContext(), Uri.parse(mZipPath));
                if (header.isZip || header.is7Zip) {
                    RomHeader extractedHeader;
                    if (header.isZip) {
                        extractedHeader = FileUtil.getHeaderFromZip(getApplicationContext(), mRomPath, mZipPath);
                    } else {
                        extractedHeader = FileUtil.getHeaderFromSevenZip(getApplicationContext(), mRomPath, mZipPath);
                    }

                    if (extractedHeader != null) {
                        isNdd = extractedHeader.isNdd;
                    }
                }
            }

            if(!NativeConfigFiles.syncConfigFiles( getApplicationContext(), mGamePrefs, mGlobalPrefs, mAppData,
                    mVideoRenderWidth, mVideoRenderHeight, mUsingNetplay, mCoreInterface.getAeBridgeLibrary())) {
                if (mGlobalPrefs.useExternalStorge && !hadInternalGameDataBeforeSync) {
                    deleteInternalGameData();
                }
                LoadingDataListener loadingFailedListener = mLoadingDataListener;
                if (loadingFailedListener != null) {
                    loadingFailedListener.loadingFinished();
                }
                mCoreStarted = false;
                mIsRunning = false;
                mServiceHandlerStarted = false;
                notifyFinish(false);
                mIsShuttingDown = false;
                exitGracefully();
                return;
            }

            if (isNdd) {
                mCoreInterface.setDdRomPath(getApplicationContext(), mGlobalPrefs.japanIplPath);
                if (TextUtils.isEmpty(mZipPath)) {
                    DocumentFile file = FileUtil.getDocumentFileSingle(getApplicationContext(), Uri.parse(mRomPath));
                    if (file != null) {
                        mCoreInterface.setDdDiskPath(getApplicationContext(), file.getName(), mRomPath);
                    }
                } else {
                    mCoreInterface.setDdDiskPath(getApplicationContext(), mRomPath, mZipPath);
                }
            }
            else {
                mCoreInterface.setDdRomPath(getApplicationContext(), mGamePrefs.idlPath64Dd);
                mCoreInterface.setDdDiskPath(getApplicationContext(), mRomHeaderName, mGamePrefs.diskPath64Dd);
            }

            boolean loadingSuccess;
            boolean coreStarted = false;
            boolean romOpened = false;
            boolean pluginsAttached = false;
            boolean raInitialized = false;

            try {
                loadingSuccess = mCoreInterface.coreStartup(mGamePrefs.getCoreUserConfigDir(), null, mGlobalPrefs.coreUserDataDir,
                        mGlobalPrefs.coreUserCacheDir) == 0;
                coreStarted = loadingSuccess;

                if (loadingSuccess && mGlobalPrefs.retroAchievementsEnabled
                        && !mGlobalPrefs.retroAchievementsUsername.isEmpty()
                        && !mGlobalPrefs.retroAchievementsToken.isEmpty()) {
                    RetroAchievementsManager.init(mCoreInterface.getAeBridgeLibrary(),
                            getApplicationContext(),
                            mGlobalPrefs.retroAchievementsUsername,
                            mGlobalPrefs.retroAchievementsToken);
                    raInitialized = true;
                }

                // Disk only games still require a ROM image, so use a dummy test ROM
                if (loadingSuccess) {
                    if (isNdd) {
                        loadingSuccess = !TextUtils.isEmpty(mGlobalPrefs.japanIplPath);

                        InputStream inputStream;
                        try {
                            inputStream = getApplicationContext().getAssets().open(mAppData.mupen64plus_test_rom_v64);
                            loadingSuccess = loadingSuccess && mCoreInterface.openRom(getApplicationContext(), inputStream);
                        } catch (IOException e) {
                            loadingSuccess = false;
                        }
                    } else {
                        if (TextUtils.isEmpty(mZipPath)) {
                            loadingSuccess = mCoreInterface.openRom(getApplicationContext(), mRomPath);
                        } else {
                            loadingSuccess = mCoreInterface.openZip(getApplicationContext(), mZipPath, mRomPath);
                        }
                    }
                    romOpened = loadingSuccess;
                }

                LoadingDataListener loadingFinishedListener = mLoadingDataListener;
                if (loadingFinishedListener != null) loadingFinishedListener.loadingFinished();

                if (loadingSuccess)
                {
                    // Attach all the plugins
                    try {
                        // When using netplay, these plugins will be set when the server tell us what they are
                        if (!mUsingNetplay) {
                            pluginsAttached = true;
                            mCoreInterface.coreAttachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_GFX, mGamePrefs.videoPluginLib.getPluginLib(), true);
                            mCoreInterface.coreAttachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_AUDIO, mGamePrefs.audioPluginLib.getPluginLib(), true);

                            if (mUseRaphnetDevicesIfAvailable) {
                                mCoreInterface.coreAttachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_INPUT, AppData.InputPlugin.RAPHNET.getPluginLib(), false);
                            } else {
                                mCoreInterface.coreAttachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_INPUT, AppData.InputPlugin.ANDROID.getPluginLib(), true);
                            }

                            mCoreInterface.coreAttachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_RSP, mGamePrefs.rspPluginLib.getPluginLib(), false);

                        } else {
                            // Attach input plugin BEFORE netplay player registration so Controls[]
                            // (pak type and RawData flag) is populated when M64CMD_NETPLAY_CONTROL_PLAYER runs.
                            pluginsAttached = true;
                            if (mUseRaphnetDevicesIfAvailable) {
                                mCoreInterface.coreAttachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_INPUT, AppData.InputPlugin.RAPHNET.getPluginLib(), false);
                            } else {
                                mCoreInterface.coreAttachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_INPUT, AppData.InputPlugin.ANDROID.getPluginLib(), true);
                            }

                            CoreServiceListener netplayListener = mListener;
                            if (netplayListener != null) {
                                netplayListener.onNetplayReady();
                            }

                            synchronized (mWaitForNetPlay) {
                                while (!mNetplayReady || mNetplayConnecting) {
                                    try {
                                        Log.i(TAG, "Waiting on netplay to start");
                                        mWaitForNetPlay.wait();
                                    } catch (InterruptedException e) {
                                        e.printStackTrace();
                                    }
                                }
                            }

                            Log.i(TAG, "Netplay is ready!");

                            if (mIsShuttingDown) {
                                loadingSuccess = false;
                            } else if (mNetplayInitSuccess) {
                                loadingSuccess = attachNetplayVideoAndRspPlugins(netplayVideoPlugin, netplayRspPlugin);
                            } else {
                                loadingSuccess = false;
                            }
                        }

                        mCoreInterface.setSelectedAudioPlugin(mGamePrefs.audioPluginLib);

                    } catch (IllegalArgumentException e) {
                        loadingSuccess = false;
                    }
                }

                if (loadingSuccess) {

                    if (mUsingNetplay) {
                        mCoreInterface.emuSetFramelimiter(true);
                        mCoreInterface.usingNetplay(true);
                    } else {
                        mCoreInterface.emuSetFramelimiter(mGlobalPrefs.isFramelimiterEnabled);

                        for (GamePrefs.CheatSelection selection : mGamePrefs.getEnabledCheats())
                        {
                            if (selection.getIndex() < mCheats.size()) {
                                CheatUtils.Cheat cheatText = mCheats.get(selection.getIndex());
                                ArrayList<CoreTypes.m64p_cheat_code> cheats = getCheat(cheatText, selection.getOption());
                                if (!cheats.isEmpty()) {
                                    mCoreInterface.coreAddCheat(cheatText.name, cheats);
                                }
                            }
                        }
                    }

                    mCoreStarted = true;
                    CoreServiceListener startedListener = mListener;
                    if (startedListener != null) {
                        startedListener.onCoreServiceStarted();
                    }

                    if (!mIsShuttingDown) {
                        if (!mIsRestarting && !mUsingNetplay)
                        {
                            final String latestSave = mGameDataManager.getLatestAutoSave();
                            RetroAchievementsManager.loadProgress(latestSave);
                            mCoreInterface.emuLoadFile(latestSave);
                        }

                        // This call blocks until emulation is stopped
                        mCoreInterface.emuStart();
                    }
                }
            } finally {
                // Core loop has exited; stop the hang watchdog so it cannot fire emuStop()
                // or kill the process while detaching plugins or syncing saves to SAF.
                mFpsCangedHandler.removeCallbacks(mLastFpsChangedChecker);

                synchronized (mNetplayConnectLock) {
                    if (mNetplayInitSuccess) {
                        mCoreInterface.closeNetplay();
                        mNetplayInitSuccess = false;
                    }
                }

                if (pluginsAttached) {
                    // Detach and shut down all plugins
                    mCoreInterface.coreDetachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_GFX);
                    mCoreInterface.coreDetachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_RSP);
                    mCoreInterface.coreDetachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_AUDIO);
                    mCoreInterface.coreDetachPlugin(CoreTypes.m64p_plugin_type.M64PLUGIN_INPUT);

                    mCoreInterface.writeGbRamData(getApplicationContext(), gbRamPaths);
                }

                // Clean up the working directory
                FileUtil.deleteFolder(new File(workingDir));

                if (raInitialized) {
                    RetroAchievementsManager.shutdown();
                }

                if (romOpened) {
                    mGameDataManager.clearOldest();

                    if (mGlobalPrefs.useExternalStorge) {
                        copyGameContentsToSdCard();
                    }

                    mCoreInterface.closeRom();
                } else if (mGlobalPrefs.useExternalStorge && !hadInternalGameDataBeforeSync) {
                    deleteInternalGameData();
                }

                if (coreStarted) {
                    mCoreInterface.emuShutdown();
                }

                mCoreStarted = false;
                mIsRunning = false;
                mServiceHandlerStarted = false;
            }

            notifyFinish(loadingSuccess);

            mIsShuttingDown = false;

            //Stop the service
            exitGracefully();
        }
    }

    private void notifyFinish(boolean loadingSuccess)
    {
        CoreServiceListener finishListener = mListener;
        if (finishListener != null)
        {
            if (!loadingSuccess && !mIsShuttingDown)
            {
                finishListener.onFailure(1);
                try {
                    Thread.sleep(2000);
                } catch (InterruptedException e) {
                    e.printStackTrace();
                }
                // Re-read listener in case Activity/Fragment rotated during the delay
                CoreServiceListener latestListener = mListener;
                if (latestListener != null) {
                    finishListener = latestListener;
                }
            }

            finishListener.onFinish();
            mListener = null;
        }
    }

    private boolean hasAnyRegularFiles(File dir)
    {
        if (dir == null || !dir.exists() || !dir.isDirectory()) {
            return false;
        }
        File[] children = dir.listFiles();
        if (children == null) {
            return false;
        }
        for (File child : children) {
            if (child.isDirectory()) {
                if (hasAnyRegularFiles(child)) {
                    return true;
                }
            } else {
                return true;
            }
        }
        return false;
    }

    private boolean hasInternalGameData()
    {
        if (hasAnyRegularFiles(new File(mGamePrefs.getGameDataDir()))) {
            return true;
        }
        if (mGlobalPrefs.useFlatGameDataPath) {
            File gameDataFolder = new File(mAppData.gameDataDir);
            File[] files = gameDataFolder.listFiles();
            if (files != null) {
                for (File f : files) {
                    if (!f.isDirectory() && GamePrefs.matchesFlatGameDataFile(
                            f.getName(), mRomGoodName, mRomHeaderName, mRomMd5)) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    private void deleteInternalGameData()
    {
        FileUtil.deleteFolder(new File(mGamePrefs.getGameDataDir()));
        if (mGlobalPrefs.useFlatGameDataPath) {
            File gameDataFolder = new File(mAppData.gameDataDir);
            FileUtil.deleteMatchingFiles(gameDataFolder,
                    fileName -> GamePrefs.matchesFlatGameDataFile(fileName, mRomGoodName, mRomHeaderName, mRomMd5));
        }
    }

    private void pruneStaleExternalAutoSaves(DocumentFile destGameDataDir)
    {
        DocumentFile gameFolder = destGameDataDir.findFile(mGamePrefs.getGameDataDirName());
        if (gameFolder == null) {
            return;
        }
        DocumentFile autoSaveFolder = gameFolder.findFile(GamePrefs.AUTO_SAVES_DIR);
        if (autoSaveFolder == null || !autoSaveFolder.isDirectory()) {
            return;
        }

        File localAutoSaveDir = new File(mGamePrefs.getAutoSaveDir());
        java.util.HashSet<String> localNames = new java.util.HashSet<>();
        File[] localFiles = localAutoSaveDir.listFiles();
        if (localFiles != null) {
            for (File f : localFiles) {
                if (!f.isDirectory()) {
                    localNames.add(f.getName());
                }
            }
        }

        DocumentFile[] remoteFiles = autoSaveFolder.listFiles();
        for (DocumentFile remote : remoteFiles) {
            String name = remote.getName();
            if (name != null && !remote.isDirectory() && !localNames.contains(name)) {
                if (!remote.delete()) {
                    Log.w(TAG, "Unable to delete stale external autosave: " + name);
                }
            }
        }
    }

    private void copyGameContentsFromSdCard()
    {
        try {
            File gameDataFolder = new File(mAppData.gameDataDir);

            DocumentFile sourceLocation = FileUtil.getDocumentFileTree(getApplicationContext(), Uri.parse(mGlobalPrefs.externalFileStoragePath));
            if (sourceLocation != null) {
                DocumentFile gameDataDir = sourceLocation.findFile(gameDataFolder.getName());

                if (gameDataDir != null) {
                    DocumentFile gameDataDirSpecific = gameDataDir.findFile(mGamePrefs.getGameDataDirName());

                    if (mGlobalPrefs.useFlatGameDataPath) {
                        FileUtil.copyMatchingFiles(getApplicationContext(), gameDataDir, gameDataFolder,
                                fileName -> GamePrefs.matchesFlatGameDataFile(fileName, mRomGoodName, mRomHeaderName, mRomMd5),
                                false);
                    }

                    if (gameDataDirSpecific != null) {
                        FileUtil.copyFolder(getApplicationContext(), gameDataDirSpecific, new File(mGamePrefs.getGameDataDir()), false);
                    }
                }
            }
        } catch (Exception e) {
            Log.e(TAG, "Failed to copy game contents from external storage", e);
        }
    }

    private void copyGameContentsToSdCard()
    {
        try {
            File gameDataFolder = new File(mAppData.gameDataDir);

            // Make sure all the right folders exist
            DocumentFile destLocation = FileUtil.getDocumentFileTree(getApplicationContext(), Uri.parse(mGlobalPrefs.externalFileStoragePath));
            if (destLocation != null) {
                destLocation = FileUtil.createFolderIfNotPresent(getApplicationContext(), destLocation, gameDataFolder.getName());
                if (destLocation != null) {
                    boolean copySuccess = FileUtil.copyFolder(getApplicationContext(), new File(mGamePrefs.getGameDataDir()), destLocation);

                    java.util.function.Predicate<String> flatMatcher =
                            fileName -> GamePrefs.matchesFlatGameDataFile(fileName, mRomGoodName, mRomHeaderName, mRomMd5);

                    if (mGlobalPrefs.useFlatGameDataPath) {
                        boolean flatCopySuccess = FileUtil.copyMatchingFiles(getApplicationContext(), gameDataFolder, destLocation, flatMatcher);
                        copySuccess = copySuccess && flatCopySuccess;
                    }

                    // Only prune stale external autosaves and delete internal copies after a full copy succeeds
                    if (copySuccess) {
                        pruneStaleExternalAutoSaves(destLocation);
                        FileUtil.deleteFolder(new File(mGamePrefs.getGameDataDir()));
                        if (mGlobalPrefs.useFlatGameDataPath) {
                            FileUtil.deleteMatchingFiles(gameDataFolder, flatMatcher);
                        }
                    } else {
                        Log.w(TAG, "External game data sync failed; retaining internal copies to prevent data loss");
                    }
                }
            }
        } catch (Exception e) {
            Log.e(TAG, "Failed to copy game contents to external storage; retaining internal copies", e);
        }
    }

    private ArrayList<CoreTypes.m64p_cheat_code> getCheat(CheatUtils.Cheat cheatText, int selectedOption)
    {
        ArrayList<CoreTypes.m64p_cheat_code> codes = new ArrayList<>();

        int indexOfOption = 0;
        int codeIndex = 0;

        //Convert address string to a list of addresses
        if( !TextUtils.isEmpty( cheatText.code ) )
        {
            String[] addressStrings;
            addressStrings = cheatText.code.split("\n");

            for(String address : addressStrings)
            {
                CoreTypes.m64p_cheat_code code = new CoreTypes.m64p_cheat_code();

                String addressString = address.substring(0, 8);
                String valueString = address.substring(address.length()-4);

                code.address = Long.valueOf(addressString, 16).intValue();
                if(!valueString.contains("?"))
                {
                    code.value = Integer.valueOf(valueString, 16);
                }
                else
                {
                    indexOfOption = codeIndex;
                }
                ++codeIndex;
                codes.add(code);
            }
        }

        //Convert options into a list of options
        if( !TextUtils.isEmpty( cheatText.option ) )
        {
            String[] optionStrings;
            optionStrings = cheatText.option.split( "\n" );

            if (selectedOption >= optionStrings.length)
            {
                selectedOption = 0;
            }

            String option = optionStrings[selectedOption];

            String valueString = option.substring(option.length()-4);
            codes.get(indexOfOption).value = Integer.valueOf(valueString, 16);
        }
        
        return codes;
    }

    @Override
    public void onCreate() {

        Log.i(TAG, "OnCreate");
        sIsServiceRunning.set(true);

        // Start up the thread running the service.  Note that we create a
        // separate thread because the service normally runs in the process's
        // main thread, which we don't want to block.  We also make it
        // background priority so CPU-intensive work will not disrupt our UI.
        mHandlerThread = new HandlerThread("ServiceStartArguments",
                Process.THREAD_PRIORITY_DEFAULT);
        mHandlerThread.start();

        // Get the HandlerThread's Looper and use it for our Handler
        Looper serviceLooper = mHandlerThread.getLooper();
        mServiceHandler = new ServiceHandler(serviceLooper);

        mAppData = new AppData(this);
        mGlobalPrefs = new GlobalPrefs( this, mAppData );

        // Register to receive messages.
        // We are registering an observer (mMessageReceiver) to receive Intents
        // with actions named "SERVICE_EVENT".
        ContextCompat.registerReceiver(
                this,
                mMessageReceiver,
                new IntentFilter(SERVICE_EVENT),
                ContextCompat.RECEIVER_NOT_EXPORTED);
    }

    public void initChannels(Context context) {

        NotificationManager notificationManager =
                (NotificationManager) context.getSystemService(Context.NOTIFICATION_SERVICE);
        NotificationChannel channel = new NotificationChannel(NOTIFICATION_CHANNEL_ID_V2,
                mRomDisplayName, NotificationManager.IMPORTANCE_LOW);
        channel.enableVibration(false);
        channel.setSound(null,null);

        if(notificationManager != null) {
            notificationManager.deleteNotificationChannel(NOTIFICATION_CHANNEL_ID);
            notificationManager.createNotificationChannel(channel);
        }
    }

    private void updateNotification()
    {
        //Show the notification

        //Intent for resuming game
        Intent notificationIntent = new Intent(this, GameActivity.class);
        notificationIntent.putExtra( ActivityHelper.Keys.ROM_PATH, mRomPath );
        notificationIntent.putExtra( ActivityHelper.Keys.ZIP_PATH, mZipPath );
        notificationIntent.putExtra( ActivityHelper.Keys.ROM_MD5, mRomMd5 );
        notificationIntent.putExtra( ActivityHelper.Keys.ROM_CRC, mRomCrc );
        notificationIntent.putExtra( ActivityHelper.Keys.ROM_HEADER_NAME, mRomHeaderName );
        notificationIntent.putExtra( ActivityHelper.Keys.ROM_COUNTRY_CODE, mRomCountryCode );
        notificationIntent.putExtra( ActivityHelper.Keys.ROM_ART_PATH, mArtPath );
        notificationIntent.putExtra( ActivityHelper.Keys.ROM_GOOD_NAME, mRomGoodName );
        notificationIntent.putExtra( ActivityHelper.Keys.ROM_DISPLAY_NAME, mRomDisplayName );
        notificationIntent.putExtra( ActivityHelper.Keys.DO_RESTART, mIsRestarting );
        notificationIntent.putExtra( ActivityHelper.Keys.VIDEO_RENDER_WIDTH, mVideoRenderWidth );
        notificationIntent.putExtra( ActivityHelper.Keys.VIDEO_RENDER_HEIGHT, mVideoRenderHeight );
        notificationIntent.putExtra( ActivityHelper.Keys.NETPLAY_ENABLED, mUsingNetplay );
        notificationIntent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK
                | Intent.FLAG_ACTIVITY_SINGLE_TOP
                | Intent.FLAG_ACTIVITY_CLEAR_TOP);
        PendingIntent pendingIntent = PendingIntent.getActivity(this, 0, notificationIntent,
                PendingIntent.FLAG_UPDATE_CURRENT |
                PendingIntent.FLAG_IMMUTABLE);

        // Route Stop and Force Exit actions straight to CoreService so stopping or killing
        // a backgrounded/hung game does not have to foreground GameActivity.
        Intent stopIntent = new Intent(this, CoreService.class);
        stopIntent.setAction(ACTION_STOP);
        PendingIntent pendingExitIntent = PendingIntent.getService(this, 1, stopIntent,
                PendingIntent.FLAG_UPDATE_CURRENT |
                PendingIntent.FLAG_IMMUTABLE);

        Intent forceExitIntent = new Intent(this, CoreService.class);
        forceExitIntent.setAction(ACTION_FORCE_EXIT);
        PendingIntent pendingForceExitIntent = PendingIntent.getService(this, 2, forceExitIntent,
                PendingIntent.FLAG_UPDATE_CURRENT |
                PendingIntent.FLAG_IMMUTABLE);

        initChannels(getBaseContext());
        NotificationCompat.Builder builder = new NotificationCompat.Builder(this, NOTIFICATION_CHANNEL_ID_V2)
                .setSmallIcon(R.drawable.icon)
                .setContentTitle(mRomDisplayName)
                .setContentIntent(pendingIntent);

        if(mIsShuttingDown)
        {
            builder.setContentText(getString(R.string.toast_shutting_down));
        }
        else if(mIsPaused)
        {
            builder.setContentText(getString(R.string.toast_paused));
        }
        else
        {
            builder.setContentText(getString(R.string.toast_running));
        }

        if (!TextUtils.isEmpty(mArtPath) && new File(mArtPath).exists())
        {
            builder.setLargeIcon(new BitmapDrawable(this.getResources(), mArtPath).getBitmap());
        }

        builder.addAction(R.drawable.ic_box, getString(R.string.inputMapActivity_stop), pendingExitIntent);
        builder.addAction(R.drawable.ic_undo, getString(R.string.menuItem_exit), pendingForceExitIntent);

        Notification notification = builder.build();
        if (mIsForeground) {
            NotificationManager notificationManager =
                    (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
            if (notificationManager != null) {
                notificationManager.notify(ONGOING_NOTIFICATION_ID, notification);
            }
            return;
        }

        try {
            startForeground(ONGOING_NOTIFICATION_ID, notification);
            mIsForeground = true;
        } catch (IllegalStateException e) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
                    && e instanceof ForegroundServiceStartNotAllowedException) {
                Log.w(TAG, "Unable to promote CoreService to foreground from background", e);
                NotificationManager notificationManager =
                        (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
                if (notificationManager != null) {
                    notificationManager.notify(ONGOING_NOTIFICATION_ID, notification);
                }
            } else {
                throw e;
            }
        }
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        Log.i(TAG, "onStartCommand");

        if(intent != null)
        {
            String action = intent.getAction();
            if (ACTION_FORCE_EXIT.equals(action)) {
                Log.w(TAG, "Force exit requested via notification");
                killCoreProcess();
                return START_NOT_STICKY;
            }
            if (ACTION_STOP.equals(action)) {
                Log.i(TAG, "Stop requested via notification");
                if (!mIsShuttingDown) {
                    if (mCoreStarted && mGlobalPrefs != null && mGlobalPrefs.maxAutoSaves != 0 && !mUsingNetplay) {
                        autoSaveState(true);
                    } else {
                        shutdownEmulator();
                    }
                }
                return START_NOT_STICKY;
            }

            if (mIsRunning || mIsShuttingDown) {
                Log.w(TAG, "CoreService already running or shutting down; ignoring new start command");
                mStartId = startId;
                return START_NOT_STICKY;
            }

            Bundle extras = intent.getExtras();

            if(extras == null) {
                throw new IllegalArgumentException("Invalid parameters passed to CoreService");
            }

            mRomGoodName = extras.getString( ActivityHelper.Keys.ROM_GOOD_NAME );
            mRomDisplayName  = extras.getString( ActivityHelper.Keys.ROM_DISPLAY_NAME );
            mRomPath = extras.getString( ActivityHelper.Keys.ROM_PATH );
            mZipPath = extras.getString( ActivityHelper.Keys.ZIP_PATH );

            mIsRestarting = extras.getBoolean( ActivityHelper.Keys.DO_RESTART, false );
            mUseRaphnetDevicesIfAvailable = extras.getBoolean( ActivityHelper.Keys.USE_RAPHNET_DEVICES, false );

            mRomMd5 = extras.getString( ActivityHelper.Keys.ROM_MD5 );
            mRomCrc = extras.getString( ActivityHelper.Keys.ROM_CRC );
            mRomHeaderName = extras.getString( ActivityHelper.Keys.ROM_HEADER_NAME );
            mRomCountryCode = extras.getByte( ActivityHelper.Keys.ROM_COUNTRY_CODE );
            mArtPath = extras.getString( ActivityHelper.Keys.ROM_ART_PATH );
            mVideoRenderWidth = extras.getInt( ActivityHelper.Keys.VIDEO_RENDER_WIDTH );
            mVideoRenderHeight = extras.getInt( ActivityHelper.Keys.VIDEO_RENDER_HEIGHT );
            mUsingNetplay = extras.getBoolean(ActivityHelper.Keys.NETPLAY_ENABLED);

            mGamePrefs = new GamePrefs( this, mRomMd5, mRomCrc, mRomHeaderName, mRomGoodName,
                    CountryCode.getCountryCode(mRomCountryCode).toString(), mAppData, mGlobalPrefs );

            mGameDataManager = new GameDataManager(mGlobalPrefs, mGamePrefs, mGlobalPrefs.maxAutoSaves);
            mGameDataManager.makeDirs();

            if (mGamePrefs.getEnabledCheats() != null && mGamePrefs.getEnabledCheats().size() != 0) {
                String countryString = String.format("%02x", mRomCountryCode).substring(0, 2);
                String regularExpression = "^" + mRomCrc.replace( ' ', '-') + "-C:" + countryString + ".*";

                BufferedReader cheatLocation = CheatUtils.getCheatsLocation(regularExpression, mAppData.mupencheat_txt);
                if( cheatLocation == null  )
                {
                    Log.w( TAG, "No cheat section found for '" + mRomCrc + "'" );
                }

                mCheats = CheatUtils.populateWithPosition( cheatLocation, mRomCrc, mRomCountryCode, getBaseContext() );
            }

            // Load the native libraries, this must be done outside the thread to prevent race conditions
            // that depend on the libraries being loaded after this call is made
            mCoreInterface.addOnFpsChangedListener( CoreService.this, 15, mCoreInterface );

            mRaphnetHandler = new RaphnetControllerHandler(getBaseContext(), this);

            if (mUseRaphnetDevicesIfAvailable) {
                mRaphnetHandler.requestDeviceAccess();
            }

            mPeriodicActionHandler.removeCallbacks(mPeriodicAction);
            mPeriodicActionHandler.postDelayed(mPeriodicAction, 500);

            // This must happen here instead of OnCreate because we only find out the rendering
            // resolution here. In direct SurfaceView mode (no post-processing shaders), GameActivity
            // hands the SurfaceView's Surface straight to ae-bridge, avoiding an offscreen
            // SurfaceTexture + ShaderDrawer pass altogether.
            mDirectSurfaceMode = ShaderLoader.isDirectSurfaceEligible(
                    mGlobalPrefs.getShaderPasses(), mGlobalPrefs.shaderScaleFactor);
            mCoreInterface.setFramePacingEnabled(mDirectSurfaceMode);
            if (!mDirectSurfaceMode && mPixelBuffer == null) {
                mPixelBuffer = new PixelBuffer(mVideoRenderWidth, mVideoRenderHeight);
                setSurface(mPixelBuffer.getSurface());
                mPixelBuffer.destroyGlContext();
            }

            updateNotification();
        }

        mStartId = startId;

        // Don't restart service if killed
        return START_NOT_STICKY;
    }

    @Override
    public void onTaskRemoved(Intent rootIntent) {
        Log.i(TAG, "onTaskRemoved");
        super.onTaskRemoved(rootIntent);

        if (mIsShuttingDown) {
            return;
        }

        if (mCoreStarted && mGlobalPrefs != null && mGlobalPrefs.maxAutoSaves != 0 && !mUsingNetplay) {
            autoSaveState(true);
        } else {
            shutdownEmulator();
        }
    }

    @Override
    public void onDestroy()
    {
        Log.i(TAG, "onDestroy");

        mFpsCangedHandler.removeCallbacks(mLastFpsChangedChecker);
        mPeriodicActionHandler.removeCallbacks(mPeriodicAction);
        mShutdownHandler.removeCallbacksAndMessages(null);

        mCoreInterface.removeOnFpsChangedListener(this);
        synchronized (mOwnedStateListeners) {
            for (CoreInterface.OnStateCallbackListener listener : mOwnedStateListeners) {
                mCoreInterface.removeOnStateCallbackListener(listener);
            }
            mOwnedStateListeners.clear();
            mPendingAutoSaveListener = null;
        }
        mPausePendingAfterSave = false;

        // Unregister since the activity is about to be closed.
        try {
            unregisterReceiver(mMessageReceiver);
        } catch (IllegalArgumentException ignored) {
        }

        shutdownRaphnetHandler();

        if (mPixelBuffer != null) {
            unsetSurface();
            destroySurface();
            mPixelBuffer.releaseSurfaceTexture();
            mPixelBuffer = null;
        } else if (mDirectSurfaceMode) {
            mCurrentDirectSurface = null;
            unsetSurface();
            destroySurface();
        }

        if (mHandlerThread != null) {
            mHandlerThread.quitSafely();
            mHandlerThread = null;
        }

        CoreServiceListener listener = mListener;
        mListener = null;
        mLoadingDataListener = null;
        if (listener != null) {
            listener.onCoreServiceDestroyed();
        }

        mCoreStarted = false;
        mIsForeground = false;
        sIsServiceRunning.set(false);
        notifyIdleListeners();
    }

    public void killCoreProcess()
    {
        Log.w(TAG, "Terminating process to recover from hung/force-exited core");

        mFpsCangedHandler.removeCallbacks(mLastFpsChangedChecker);
        mPeriodicActionHandler.removeCallbacks(mPeriodicAction);
        mShutdownHandler.removeCallbacksAndMessages(null);

        mIsShuttingDown = true;
        mIsRunning = false;
        mCoreStarted = false;
        mServiceHandlerStarted = false;
        mIsForeground = false;
        sIsCoreActive.set(false);
        sIsServiceRunning.set(false);

        stopForeground(STOP_FOREGROUND_REMOVE);
        NotificationManager notificationManager =
                (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        if (notificationManager != null) {
            notificationManager.cancel(ONGOING_NOTIFICATION_ID);
        }
        stopSelf(mStartId);

        CoreServiceListener finishListener = mListener;
        mListener = null;
        mLoadingDataListener = null;
        if (finishListener != null) {
            finishListener.onFinish();
        }

        // Queue process termination after onFinish()'s main-thread runnable finishes GameActivity,
        // so ActivityManagerService marks GameActivity finished instead of auto-recreating the
        // hung ROM in a new process.
        mShutdownHandler.post(() -> {
            Process.killProcess(Process.myPid());
            System.exit(0);
        });
    }

    @SuppressWarnings({"deprecation", "RedundantSuppression"})
    public void exitGracefully()
    {
        mFpsCangedHandler.removeCallbacks(mLastFpsChangedChecker);
        mPeriodicActionHandler.removeCallbacks(mPeriodicAction);
        mShutdownHandler.removeCallbacksAndMessages(null);

        synchronized (mOwnedStateListeners) {
            for (CoreInterface.OnStateCallbackListener listener : mOwnedStateListeners) {
                mCoreInterface.removeOnStateCallbackListener(listener);
            }
            mOwnedStateListeners.clear();
            mPendingAutoSaveListener = null;
        }
        mPausePendingAfterSave = false;

        shutdownRaphnetHandler();

        //Stop the service
        mIsForeground = false;
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf(mStartId);
    }

    private synchronized void shutdownRaphnetHandler()
    {
        if (mUseRaphnetDevicesIfAvailable && mRaphnetHandler != null) {
            mRaphnetHandler.shutdownAccess();
            mRaphnetHandler = null;
        }
    }

    @Override
    public IBinder onBind(Intent intent) {
        return mBinder;
    }

    public void setCoreServiceListener(CoreServiceListener coreServiceListener)
    {
        Log.i(TAG, "setCoreServiceListener");
        mListener = coreServiceListener;
    }

    private void dispatchServiceHandlerStart()
    {
        if (!mServiceHandlerStarted && !mIsShuttingDown && mServiceHandler != null) {
            mServiceHandlerStarted = true;
            // For each start request, send a message to start a job and deliver the
            // start ID so we know which request we're stopping when we finish the job
            Message msg = mServiceHandler.obtainMessage();
            msg.arg1 = mStartId;
            mServiceHandler.sendMessage(msg);
        }
    }

    public void startEmulationIfNeeded()
    {
        if (!mIsRunning && !mIsShuttingDown)
        {
            mIsRunning = true;

            // Don't start yet unless the Raphnet device is ready or we are not using a
            // Raphnet device
            if (!mUseRaphnetDevicesIfAvailable || (mRaphnetHandler != null && mRaphnetHandler.isReady())) {
                dispatchServiceHandlerStart();
            }
        }
    }

    public void clearListeners(CoreServiceListener coreServiceListener, LoadingDataListener loadingDataListener)
    {
        if (mListener == coreServiceListener) {
            mListener = null;
        }
        if (mLoadingDataListener == loadingDataListener) {
            mLoadingDataListener = null;
        }
    }

    public void setLoadingDataListener(LoadingDataListener loadingDataListener)
    {
        Log.i(TAG, "setLoadingDataListener");
        mLoadingDataListener = loadingDataListener;
    }

    @Override
    public void onDeviceReady() {

        // Raphnet device is ready, start if we have been requested to start running
        if(mIsRunning && !mIsShuttingDown)
        {
            dispatchServiceHandlerStart();
        }
    }

    Runnable mPeriodicAction = new Runnable() {
        @Override
        public void run() {
            //If we are paused and we are still somehow swapping buffers
            //then pause again. This can happen if the user pauses the emulator
            //before it's done starting.
            if(mIsPaused)
            {
                mCoreInterface.emuPause();
            }

            synchronized (mWaitForNetPlay) {
                if (mNetplayReady) {
                    mWaitForNetPlay.notify();
                }
            }

            mPeriodicActionHandler.removeCallbacks(mPeriodicAction);
            mPeriodicActionHandler.postDelayed(mPeriodicAction, 500);
        }
    };

    Runnable mLastFpsChangedChecker = new Runnable() {
        @Override
        public void run() {
            long seconds = System.currentTimeMillis() / 1000L;

            // Use a 60 second timeout before terminating the process for a hung core
            if(seconds - mLastFpsChangedTime > 60)
            {
                Log.e(TAG, "Core unresponsive during shutdown for >60s; killing process");
                killCoreProcess();
                return;
            }

            // Retry emuStop() without resetting mLastFpsChangedTime
            tryShutdown();
        }
    };

    @Override
    public void onFpsChanged(int newValue) {
        mLastFpsChangedTime = System.currentTimeMillis() / 1000L;

        CoreServiceListener listener = mListener;
        if (listener != null) {
            listener.onFpsChanged(newValue);
        }
    }
}
