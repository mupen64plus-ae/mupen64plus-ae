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
package paulscode.android.mupen64plusae.task;

import android.app.ForegroundServiceStartNotAllowedException;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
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
import android.text.TextUtils;
import android.util.Log;

import androidx.core.app.NotificationCompat;
import androidx.documentfile.provider.DocumentFile;

import paulscode.android.mupen64plusae.R;

import java.io.File;
import java.util.ArrayList;

import paulscode.android.mupen64plusae.ActivityHelper;
import paulscode.android.mupen64plusae.GalleryActivity;
import paulscode.android.mupen64plusae.dialog.ProgressDialog;
import paulscode.android.mupen64plusae.dialog.ProgressDialog.OnCancelListener;
import paulscode.android.mupen64plusae.persistent.GamePrefs;
import paulscode.android.mupen64plusae.util.FileUtil;

public class DeleteFilesService extends Service {
    private ArrayList<String> mDeletePath;
    private ArrayList<String> mDeleteFilter;
    private String mFlatGameDataDir;
    private String mGameDataSubdir;
    private String mRomGoodName;
    private String mRomHeaderName;
    private String mRomMd5;
    private Uri mExternalTreeUri;

    private int mStartId;
    private int mStartedId = -1;
    private volatile boolean mFinished = false;
    private volatile boolean mIsForeground = false;
    private HandlerThread mHandlerThread;
    private ServiceHandler mServiceHandler;

    private final IBinder mBinder = new LocalBinder();
    private volatile DeleteFilesListener mListener = null;

    final static int ONGOING_NOTIFICATION_ID = 4;

    final static String NOTIFICATION_CHANNEL_ID = "DeleteFilesServiceChannel";
    final static String NOTIFICATION_CHANNEL_ID_V2 = "DeleteFilesServiceChannelV2";

    public interface DeleteFilesListener {
        //This is called once deleting files is finished
        void onDeleteFilesFinished();

        //This is called when the service is destroyed
        void onDeleteFilesServiceDestroyed();

        //This is called to get a progress dialog object
        ProgressDialog GetProgressDialog();
    }

    /**
     * Class used for the client Binder.  Because we know this service always
     * runs in the same process as its clients, we don't need to deal with IPC.
     */
    public class LocalBinder extends Binder {
        public DeleteFilesService getService() {
            // Return this instance of DeleteFilesService so clients can call public methods
            return DeleteFilesService.this;
        }
    }

    // Handler that receives messages from the thread
    private final class ServiceHandler extends Handler {
        ServiceHandler(Looper looper) {
            super(looper);
        }

        @Override
        public void handleMessage(Message msg) {

            //Check for error conditions
            if (mDeletePath == null && mFlatGameDataDir == null && mExternalTreeUri == null) {
                mFinished = true;
                DeleteFilesListener listener = mListener;
                if (listener != null) {
                    listener.onDeleteFilesFinished();
                }

                mIsForeground = false;
                stopForeground(STOP_FOREGROUND_REMOVE);
                stopSelf(msg.arg1);
                return;
            }

            if (mDeletePath != null && mDeleteFilter != null) {
                int count = Math.min(mDeletePath.size(), mDeleteFilter.size());
                for (int index = 0; index < count; ++index) {
                    if (mDeletePath.get(index) != null) {
                        if (TextUtils.isEmpty(mDeleteFilter.get(index))) {
                            FileUtil.deleteFolder(new File(mDeletePath.get(index)));
                        } else {
                            FileUtil.deleteFileFilter(new File(mDeletePath.get(index)), mDeleteFilter.get(index));
                        }
                    }
                }
            }

            if (!TextUtils.isEmpty(mFlatGameDataDir)) {
                FileUtil.deleteMatchingFiles(new File(mFlatGameDataDir),
                        fileName -> GamePrefs.matchesFlatGameDataFile(fileName, mRomGoodName, mRomHeaderName, mRomMd5));
            }

            if (mExternalTreeUri != null) {
                deleteExternalGameData();
            }

            mFinished = true;
            DeleteFilesListener listener = mListener;
            if (listener != null) {
                listener.onDeleteFilesFinished();
            }

            // Stop the service using the startId, so that we don't stop
            // the service in the middle of handling another job
            mIsForeground = false;
            stopForeground(STOP_FOREGROUND_REMOVE);
            stopSelf(msg.arg1);
        }
    }

    private void deleteExternalGameData() {
        try {
            DocumentFile tree = FileUtil.getDocumentFileTree(getApplicationContext(), mExternalTreeUri);
            if (tree == null) {
                return;
            }
            String gameDataFolderName = !TextUtils.isEmpty(mFlatGameDataDir)
                    ? new File(mFlatGameDataDir).getName()
                    : "GameData";
            DocumentFile gameDataDir = tree.findFile(gameDataFolderName);
            if (gameDataDir == null || !gameDataDir.isDirectory()) {
                return;
            }

            if (!TextUtils.isEmpty(mGameDataSubdir)) {
                DocumentFile gameFolder = gameDataDir.findFile(mGameDataSubdir);
                if (gameFolder != null && !gameFolder.delete()) {
                    Log.w("DeleteFilesService", "Couldn't delete external game folder: " + mGameDataSubdir);
                }
            }

            DocumentFile[] files = gameDataDir.listFiles();
            for (DocumentFile file : files) {
                String name = file.getName();
                if (!file.isDirectory() && GamePrefs.matchesFlatGameDataFile(name, mRomGoodName, mRomHeaderName, mRomMd5)) {
                    if (!file.delete()) {
                        Log.w("DeleteFilesService", "Couldn't delete external flat save: " + name);
                    }
                }
            }
        } catch (Exception e) {
            Log.e("DeleteFilesService", "Failed to delete external game data", e);
        }
    }

    public void initChannels(Context context) {

        NotificationManager notificationManager =
                (NotificationManager) context.getSystemService(Context.NOTIFICATION_SERVICE);

        if (notificationManager != null) {
            NotificationChannel channel = new NotificationChannel(NOTIFICATION_CHANNEL_ID_V2,
                    getString(R.string.pathDeletingFilesTask_title), NotificationManager.IMPORTANCE_LOW);
            channel.enableVibration(false);
            channel.setSound(null,null);
            notificationManager.deleteNotificationChannel(NOTIFICATION_CHANNEL_ID);
            notificationManager.createNotificationChannel(channel);
        }
    }

    @Override
    public void onCreate() {
        // Start up the thread running the service.  Note that we create a
        // separate thread because the service normally runs in the process's
        // main thread, which we don't want to block.  We also make it
        // background priority so CPU-intensive work will not disrupt our UI.
        mHandlerThread = new HandlerThread("DeleteFilesService",
                Process.THREAD_PRIORITY_BACKGROUND);
        mHandlerThread.start();

        // Get the HandlerThread's Looper and use it for our Handler
        Looper serviceLooper = mHandlerThread.getLooper();
        mServiceHandler = new ServiceHandler(serviceLooper);
    }

    private void promoteToForeground() {
        if (mIsForeground) {
            return;
        }

        //Show the notification
        initChannels(getApplicationContext());
        Intent notificationIntent = new Intent(this, GalleryActivity.class);
        PendingIntent pendingIntent = PendingIntent.getActivity(this, 0, notificationIntent, PendingIntent.FLAG_IMMUTABLE);
        NotificationCompat.Builder builder =
                new NotificationCompat.Builder(this, NOTIFICATION_CHANNEL_ID_V2).setSmallIcon(R.drawable.icon)
                        .setContentTitle(getString(R.string.pathDeletingFilesTask_title))
                        .setContentText(getString(R.string.toast_pleaseWait))
                        .setContentIntent(pendingIntent);
        try {
            startForeground(ONGOING_NOTIFICATION_ID, builder.build());
            mIsForeground = true;
        } catch (IllegalStateException e) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
                    && e instanceof ForegroundServiceStartNotAllowedException) {
                Log.w("DeleteFilesService", "Unable to start foreground service from background", e);
            } else {
                throw e;
            }
        }
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        promoteToForeground();
        if (intent != null) {
            Bundle extras = intent.getExtras();

            if (extras != null) {
                mDeletePath = extras.getStringArrayList(ActivityHelper.Keys.DELETE_PATH);
                mDeleteFilter = extras.getStringArrayList(ActivityHelper.Keys.DELETE_FILTER);
                mFlatGameDataDir = extras.getString(ActivityHelper.Keys.DELETE_FLAT_DIR);
                mGameDataSubdir = extras.getString(ActivityHelper.Keys.DELETE_GAME_SUBDIR);
                mRomGoodName = extras.getString(ActivityHelper.Keys.ROM_GOOD_NAME);
                mRomHeaderName = extras.getString(ActivityHelper.Keys.ROM_HEADER_NAME);
                mRomMd5 = extras.getString(ActivityHelper.Keys.ROM_MD5);
                String extUri = extras.getString(ActivityHelper.Keys.DELETE_EXTERNAL_URI);
                mExternalTreeUri = !TextUtils.isEmpty(extUri) ? Uri.parse(extUri) : null;
            }
        }

        mFinished = false;
        mStartId = startId;

        // Don't restart service if killed
        return START_NOT_STICKY;
    }

    @Override
    public void onTimeout(int startId, int fgsType) {
        Log.w("DeleteFilesService", "Foreground service timed out; stopping");
        mIsForeground = false;
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf(startId);
    }

    @Override
    public void onDestroy() {
        if (mIsForeground) {
            mIsForeground = false;
            stopForeground(STOP_FOREGROUND_REMOVE);
        }
        if (mHandlerThread != null) {
            mHandlerThread.quitSafely();
            mHandlerThread = null;
        }

        DeleteFilesListener listener = mListener;
        mListener = null;
        if (listener != null) {
            listener.onDeleteFilesServiceDestroyed();
        }
    }

    @Override
    public IBinder onBind(Intent intent) {
        return mBinder;
    }

    public boolean isFinished() {
        return mFinished;
    }

    public void setDeleteFilesListener(DeleteFilesListener deleteFilesListener) {
        mListener = deleteFilesListener;

        // Only enqueue work once per startId so reattaching on rotation does not duplicate deletion
        if (mStartedId != mStartId) {
            mStartedId = mStartId;
            mFinished = false;
            Message msg = mServiceHandler.obtainMessage();
            msg.arg1 = mStartId;
            mServiceHandler.sendMessage(msg);
        }
    }

    public void clearListener(DeleteFilesListener listener) {
        if (mListener == listener) {
            mListener = null;
        }
    }
}
