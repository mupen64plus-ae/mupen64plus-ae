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
import android.util.Log;

import androidx.annotation.NonNull;
import androidx.core.app.NotificationCompat;
import androidx.documentfile.provider.DocumentFile;

import paulscode.android.mupen64plusae.R;

import java.io.File;

import paulscode.android.mupen64plusae.ActivityHelper;
import paulscode.android.mupen64plusae.ImportExportActivity;
import paulscode.android.mupen64plusae.cheat.CheatUtils;
import paulscode.android.mupen64plusae.dialog.ProgressDialog;
import paulscode.android.mupen64plusae.persistent.AppData;
import paulscode.android.mupen64plusae.persistent.GlobalPrefs;
import paulscode.android.mupen64plusae.util.FileUtil;

@SuppressWarnings("FieldCanBeLocal")
public class CopyFromSdService extends Service
{
    private Uri mSourcePath = null;
    private File mDestinationPath = null;
    private Uri mDestTreeUri = null;
    private boolean mMergeCheats = false;
    
    private int mStartId;
    private int mStartedId = -1;
    private volatile boolean mIsForeground = false;
    private HandlerThread mHandlerThread;
    private Looper mServiceLooper;
    private ServiceHandler mServiceHandler;
    private volatile boolean mCancelled = false;
    private volatile boolean mFinished = false;
    private volatile boolean mSuccess = false;

    private final IBinder mBinder = new LocalBinder();
    private volatile CopyFilesListener mListener = null;

    final static int ONGOING_NOTIFICATION_ID = 7;
    final static String LEGACY_NOTIFICATION_CHANNEL_ID = "CopyFilesServiceChannel";
    final static String NOTIFICATION_CHANNEL_ID = "CopyFromSdServiceChannel";
    
    public interface CopyFilesListener
    {
        //This is called once the task is complete
        void onCopyFromSdFinished(boolean success, boolean cancelled);
        
        //This is called when the service is destroyed
        void onCopyFromSdServiceDestroyed();
        
        //This is called to get a progress dialog object
        ProgressDialog GetProgressDialog();
    }

    /**
     * Class used for the client Binder.  Because we know this service always
     * runs in the same process as its clients, we don't need to deal with IPC.
     */
    public class LocalBinder extends Binder {
        public CopyFromSdService getService() {
            // Return this instance of this class so clients can call public methods
            return CopyFromSdService.this;
        }
    }

    // Handler that receives messages from the thread
    private final class ServiceHandler extends Handler {
        ServiceHandler(Looper looper) {
            super(looper);
        }
        
        @Override
        public void handleMessage(@NonNull Message msg) {
            boolean success = false;

            //Check for error conditions
            if (mSourcePath != null && mDestinationPath != null) {
                try {
                    DocumentFile sourceLocation = FileUtil.getDocumentFileTree(getApplicationContext(), mSourcePath);
                    if (sourceLocation != null && sourceLocation.getName() != null) {
                        if (!sourceLocation.getName().equals(mDestinationPath.getName())) {
                            sourceLocation = sourceLocation.findFile(mDestinationPath.getName());
                        }
                        if (sourceLocation != null) {
                            if (mDestTreeUri != null) {
                                DocumentFile destRoot = FileUtil.getDocumentFileTree(getApplicationContext(), mDestTreeUri);
                                DocumentFile destFolder = destRoot != null
                                        ? FileUtil.createFolderIfNotPresent(getApplicationContext(), destRoot, mDestinationPath.getName())
                                        : null;
                                if (destFolder != null) {
                                    success = copyDocumentFolderContents(getApplicationContext(), sourceLocation, destFolder);
                                }
                            } else {
                                success = copyFolder(sourceLocation, mDestinationPath);
                            }
                        }
                    }

                    if (success && !mCancelled && mMergeCheats) {
                        AppData appData = new AppData(getApplicationContext());
                        GlobalPrefs globalPrefs = new GlobalPrefs(getApplicationContext(), appData);
                        CheatUtils.mergeCheatFiles(appData.mupencheat_default, globalPrefs.customCheats_txt, appData.mupencheat_txt);
                    }
                } catch (Exception e) {
                    Log.e("CopyFromSdService", "Import failed", e);
                    success = false;
                }
            }

            mSuccess = success && !mCancelled;
            mFinished = true;

            CopyFilesListener listener = mListener;
            if (listener != null)
            {
                listener.onCopyFromSdFinished(mSuccess, mCancelled);
            }

            // Stop the service using the startId, so that we don't stop
            // the service in the middle of handling another job
            mIsForeground = false;
            stopForeground(STOP_FOREGROUND_REMOVE);
            stopSelf(msg.arg1);
        }
    }

    private boolean copyDocumentFolderContents(Context context, DocumentFile srcDir, DocumentFile destDir)
    {
        if (srcDir == null || destDir == null || mCancelled) {
            return false;
        }

        boolean success = true;
        DocumentFile[] children = srcDir.listFiles();
        for (DocumentFile child : children) {
            if (mCancelled) {
                return false;
            }
            String name = child.getName();
            if (!FileUtil.isSafeFileName(name)) {
                Log.w("CopyFromSdService", "Skipping unsafe SAF entry name: " + name);
                success = false;
                continue;
            }
            if (child.isDirectory()) {
                DocumentFile nextDest = FileUtil.createFolderIfNotPresent(context, destDir, name);
                if (nextDest == null || !copyDocumentFolderContents(context, child, nextDest)) {
                    success = false;
                }
            } else {
                DocumentFile targetFile = destDir.findFile(name);
                if (targetFile == null) {
                    targetFile = destDir.createFile("", name);
                }
                if (targetFile == null || !FileUtil.copyUriToUri(context, child.getUri(), targetFile.getUri(), () -> mCancelled)) {
                    success = false;
                }
            }
        }
        return success && !mCancelled;
    }

    /**
     * Copies a {@code src} {@link DocumentFile} to a desired destination represented by a {@code dest}
     * {@link File}.
     *
     * @param src         Source file
     * @param dest        Desired destination
     * @return True if the copy succeeded, false otherwise.
     */
    public boolean copyFolder(DocumentFile src, File dest )
    {
        if(src == null)
        {
            Log.e( "copyFile", "src null" );
            return false;
        }

        if( dest == null )
        {
            Log.e( "copyFile", "dest null" );
            return false;
        }

        if (mCancelled) {
            return false;
        }

        if (src.isDirectory()) {
            FileUtil.makeDirs(dest.getPath());

            boolean success = true;
            DocumentFile[] files = src.listFiles();
            for (DocumentFile file : files) {
                if (mCancelled) {
                    return false;
                }
                String fileName = file.getName();
                if (!FileUtil.isSafeFileName(fileName)) {
                    Log.w("copyFile", "Skipping unsafe SAF entry name: " + fileName);
                    success = false;
                    continue;
                }
                File newDest = new File(dest, fileName);
                if (!copyFolder(file, newDest)) {
                    success = false;
                }
            }
            return success && !mCancelled;
        } else {
            return FileUtil.copyUriToFile(getApplicationContext(), src.getUri(), dest, () -> mCancelled);
        }
    }

    public void initChannels(Context context) {

        NotificationManager notificationManager =
                (NotificationManager) context.getSystemService(Context.NOTIFICATION_SERVICE);

        if (notificationManager != null) {
            NotificationChannel channel = new NotificationChannel(NOTIFICATION_CHANNEL_ID,
                    getString(R.string.importExportActivity_importDialogTitle), NotificationManager.IMPORTANCE_LOW);
            channel.enableVibration(false);
            channel.setSound(null,null);

            notificationManager.deleteNotificationChannel(LEGACY_NOTIFICATION_CHANNEL_ID);
            notificationManager.createNotificationChannel(channel);
        }
    }

    @Override
    public void onCreate() {
      // Start up the thread running the service.  Note that we create a
      // separate thread because the service normally runs in the process's
      // main thread, which we don't want to block.  We also make it
      // background priority so CPU-intensive work will not disrupt our UI.
      mHandlerThread = new HandlerThread("CopyFromSdService",
              Process.THREAD_PRIORITY_BACKGROUND);
      mHandlerThread.start();

      // Get the HandlerThread's Looper and use it for our Handler
      mServiceLooper = mHandlerThread.getLooper();
      mServiceHandler = new ServiceHandler(mServiceLooper);
    }

    private void promoteToForeground() {
      if (mIsForeground) {
          return;
      }

      //Show the notification
      initChannels(getApplicationContext());
      Intent notificationIntent = new Intent(this, ImportExportActivity.class);
      PendingIntent pendingIntent = PendingIntent.getActivity(this, 0, notificationIntent, PendingIntent.FLAG_IMMUTABLE);
      NotificationCompat.Builder builder =
          new NotificationCompat.Builder(this, NOTIFICATION_CHANNEL_ID).setSmallIcon(R.drawable.icon)
          .setContentTitle(getString(R.string.importExportActivity_importDialogTitle))
          .setContentText(getString(R.string.toast_pleaseWait))
          .setContentIntent(pendingIntent);
      try {
          startForeground(ONGOING_NOTIFICATION_ID, builder.build());
          mIsForeground = true;
      } catch (IllegalStateException e) {
          if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
                  && e instanceof ForegroundServiceStartNotAllowedException) {
              Log.w("CopyFromSdService", "Unable to start foreground service from background", e);
          } else {
              throw e;
          }
      }
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        promoteToForeground();
        if(intent != null)
        {
            Bundle extras = intent.getExtras();
            if (extras != null) {
                String filePath = extras.getString(ActivityHelper.Keys.FILE_PATH);
                String uriString = extras.getString(ActivityHelper.Keys.FILE_URI);
                String destTreeUri = extras.getString(ActivityHelper.Keys.DEST_TREE_URI);

                mSourcePath = uriString != null ? Uri.parse(uriString) : null;
                mDestinationPath = filePath != null ? new File(filePath) : null;
                mDestTreeUri = destTreeUri != null ? Uri.parse(destTreeUri) : null;
                mMergeCheats = extras.getBoolean(ActivityHelper.Keys.MERGE_CHEATS, false);
            }
        }

        mFinished = false;
        mSuccess = false;
        mStartId = startId;

        // Don't restart service if killed
        return START_NOT_STICKY;
    }
    
    @Override
    public void onTimeout(int startId, int fgsType)
    {
        Log.w("CopyFromSdService", "Foreground service timed out; stopping");
        mCancelled = true;
        mIsForeground = false;
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf(startId);
    }

    @Override
    public void onDestroy()
    {
        mCancelled = true;

        if (mIsForeground) {
            mIsForeground = false;
            stopForeground(STOP_FOREGROUND_REMOVE);
        }

        if (mHandlerThread != null) {
            mHandlerThread.quitSafely();
            mHandlerThread = null;
        }

        CopyFilesListener listener = mListener;
        mListener = null;
        if (listener != null)
        {
            listener.onCopyFromSdServiceDestroyed();
        }
    }

    @Override
    public IBinder onBind(Intent intent) {
        return mBinder;
    }
    
    public boolean isFinished()
    {
        return mFinished;
    }

    public boolean isSuccess()
    {
        return mSuccess;
    }

    public boolean isCancelled()
    {
        return mCancelled;
    }

    public void setCopyFromSdListener(CopyFilesListener copyFilesListener)
    {
        mListener = copyFilesListener;
        if (mListener != null && mListener.GetProgressDialog() != null) {
            mListener.GetProgressDialog().setOnCancelListener(() -> mCancelled = true);
        }

        // Only enqueue work once per startId so reattaching on rotation does not duplicate import
        if (mStartedId != mStartId) {
            mStartedId = mStartId;
            mCancelled = false;
            mFinished = false;
            mSuccess = false;
            Message msg = mServiceHandler.obtainMessage();
            msg.arg1 = mStartId;
            mServiceHandler.sendMessage(msg);
        }
    }

    public void clearListener(CopyFilesListener listener)
    {
        if (mListener == listener) {
            mListener = null;
        }
    }
}
