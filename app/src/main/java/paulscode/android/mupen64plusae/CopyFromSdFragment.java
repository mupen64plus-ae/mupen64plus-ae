/*
 * Mupen64PlusAE, an N64 emulator for the Android platform
 * 
 * Copyright (C) 2015 Paul Lamb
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

package paulscode.android.mupen64plusae;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Context;
import android.content.ServiceConnection;
import android.net.Uri;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;

import androidx.annotation.NonNull;
import androidx.fragment.app.Fragment;
import androidx.lifecycle.ViewModel;
import androidx.lifecycle.ViewModelProvider;

import java.io.File;

import paulscode.android.mupen64plusae.dialog.ProgressDialog;
import paulscode.android.mupen64plusae.task.CopyFromSdService;
import paulscode.android.mupen64plusae.task.CopyFromSdService.CopyFilesListener;
import paulscode.android.mupen64plusae.task.CopyFromSdService.LocalBinder;

@SuppressWarnings({"unused", "WeakerAccess", "RedundantSuppression"})
public class CopyFromSdFragment extends Fragment implements CopyFilesListener
{
    public interface OnFinishListener
    {
        /**
         * Will be called once import finishes
         */
        void onCopyFromSdFinished(boolean success, boolean cancelled);
    }

    //Progress dialog for extracting textures
    private ProgressDialog mProgress = null;

    public static class DataViewModel extends ViewModel {

        public DataViewModel() {}

        //Service connection for the progress dialog
        ServiceConnection mServiceConnection;
        Context mBoundAppContext;
        boolean mIsServiceBound = false;
        LocalBinder mBinder = null;

        void unbindServiceSafely() {
            if (mIsServiceBound && mBoundAppContext != null && mServiceConnection != null) {
                mIsServiceBound = false;
                try {
                    mBoundAppContext.unbindService(mServiceConnection);
                } catch (IllegalArgumentException ignored) {
                }
                mServiceConnection = null;
                mBinder = null;
                mBoundAppContext = null;
            }
        }

        @Override
        protected void onCleared() {
            super.onCleared();
            unbindServiceSafely();
        }

        final Handler mMainHandler = new Handler(Looper.getMainLooper());
        Uri mSource = null;
        File mDestination = null;
        Uri mDestTreeUri = null;
        boolean mMergeCheats = false;

        boolean mInProgress = false;
        boolean mNotifyFinishedOnAttach = false;
        boolean mLastSuccess = false;
        boolean mLastCancelled = false;
        CopyFromSdFragment mCurrentFragment = null;
    }

    DataViewModel mViewModel;

    @Override
    public void onAttach(@NonNull Context context) {
        super.onAttach(context);

        mViewModel = new ViewModelProvider(requireActivity()).get(DataViewModel.class);
        mViewModel.mCurrentFragment = this;

        if (mViewModel.mNotifyFinishedOnAttach) {
            mViewModel.mNotifyFinishedOnAttach = false;
            mViewModel.mInProgress = false;
            mViewModel.unbindServiceSafely();
            Activity activity = requireActivity();
            if (activity instanceof OnFinishListener) {
                ((OnFinishListener) activity).onCopyFromSdFinished(mViewModel.mLastSuccess, mViewModel.mLastCancelled);
            }
        } else if(mViewModel.mInProgress)
        {
            if (mViewModel.mBinder != null && mViewModel.mBinder.getService().isFinished()) {
                CopyFromSdService service = mViewModel.mBinder.getService();
                boolean success = service.isSuccess();
                boolean cancelled = service.isCancelled();
                mViewModel.mInProgress = false;
                mViewModel.unbindServiceSafely();
                Activity activity = requireActivity();
                if (activity instanceof OnFinishListener) {
                    ((OnFinishListener) activity).onCopyFromSdFinished(success, cancelled);
                }
                return;
            }
            Activity activity = requireActivity();
            CharSequence title = getString(R.string.importExportActivity_importDialogTitle);
            CharSequence message = getString(R.string.toast_pleaseWait);
            mProgress = new ProgressDialog(mProgress, activity, title, "", message, true);
            mProgress.show();

            if (mViewModel.mBinder != null) {
                mViewModel.mBinder.getService().setCopyFromSdListener(mViewModel.mCurrentFragment);
            }
        }
    }
    
    @Override
    public void onDetach()
    {
        //This can be null if this fragment is never utilized and this will be called on shutdown
        if(mProgress != null)
        {
            mProgress.dismiss();
            mProgress = null;
        }
        if (mViewModel != null) {
            if (mViewModel.mBinder != null) {
                mViewModel.mBinder.getService().clearListener(this);
            }
            if (mViewModel.mCurrentFragment == this) {
                mViewModel.mCurrentFragment = null;
            }
        }
        
        super.onDetach();
    }

    @Override
    public void onCopyFromSdFinished(boolean success, boolean cancelled)
    {
        final DataViewModel vm = mViewModel;
        if (vm == null) return;

        vm.mMainHandler.post(() -> {
            vm.mLastSuccess = success;
            vm.mLastCancelled = cancelled;
            CopyFromSdFragment current = vm.mCurrentFragment;
            Activity activity = current != null ? current.getActivity() : null;
            if (activity instanceof OnFinishListener && !activity.isFinishing() && !activity.isDestroyed()) {
                ((OnFinishListener) activity).onCopyFromSdFinished(success, cancelled);
            } else if (activity == null) {
                vm.mNotifyFinishedOnAttach = true;
            }
        });
    }
    
    @Override
    public void onCopyFromSdServiceDestroyed()
    {
        final DataViewModel vm = mViewModel;
        if (vm == null) return;

        vm.mMainHandler.post(() -> {
            vm.mInProgress = false;
            vm.unbindServiceSafely();
            CopyFromSdFragment current = vm.mCurrentFragment;
            if (current != null && current.mProgress != null) {
                current.mProgress.dismiss();
                current.mProgress = null;
            }
        });
    }

    @Override
    public ProgressDialog GetProgressDialog()
    {
        return mProgress;
    }

    public void copyFromSd( Uri source, File destination )
    {
        copyFromSd(source, destination, null, false);
    }

    public void copyFromSd( Uri source, File destination, Uri destTreeUri, boolean mergeCheats )
    {
        if (mViewModel != null) {
            mViewModel.mSource = source;
            mViewModel.mDestination = destination;
            mViewModel.mDestTreeUri = destTreeUri;
            mViewModel.mMergeCheats = mergeCheats;
            try {
                actuallyCopyFiles(requireActivity());
            } catch (java.lang.IllegalStateException e) {
                e.printStackTrace();
            }
        }
    }
    
    private void actuallyCopyFiles(Activity activity)
    {
        mViewModel.mInProgress = true;
        
        CharSequence title = getString( R.string.importExportActivity_importDialogTitle );
        CharSequence message = getString( R.string.toast_pleaseWait );
        mProgress = new ProgressDialog( mProgress, activity, title, "", message, true );
        mProgress.show();
        
        mViewModel.unbindServiceSafely();

        /* Defines callbacks for service binding, passed to bindService() */
        mViewModel.mServiceConnection = new ServiceConnection() {
            
            @Override
            public void onServiceConnected(ComponentName className, IBinder service) {

                // We've bound to LocalService, cast the IBinder and get LocalService instance
                mViewModel.mBinder = (LocalBinder) service;
                CopyFromSdFragment current = mViewModel.mCurrentFragment;
                if (current != null) {
                    CopyFromSdService copyFromSdService = mViewModel.mBinder.getService();
                    copyFromSdService.setCopyFromSdListener(current);
                }
            }

            @Override
            public void onServiceDisconnected(ComponentName arg0) {
                //Nothing to do here
            }
        };

        // Asynchronously copy data to SD
        Context appContext = activity.getApplicationContext();
        mViewModel.mBoundAppContext = appContext;
        mViewModel.mIsServiceBound = true;
        ActivityHelper.startCopyFromSdService(appContext, mViewModel.mServiceConnection,
                mViewModel.mSource, mViewModel.mDestination, mViewModel.mDestTreeUri, mViewModel.mMergeCheats);
    }
    
    public boolean IsInProgress()
    {
        return mViewModel != null && mViewModel.mInProgress;
    }
}