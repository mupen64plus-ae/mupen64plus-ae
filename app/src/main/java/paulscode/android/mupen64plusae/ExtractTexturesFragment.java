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
import androidx.documentfile.provider.DocumentFile;
import androidx.fragment.app.Fragment;
import androidx.lifecycle.ViewModel;
import androidx.lifecycle.ViewModelProvider;

import paulscode.android.mupen64plusae.dialog.ProgressDialog;
import paulscode.android.mupen64plusae.task.ExtractTexturesService;
import paulscode.android.mupen64plusae.task.ExtractTexturesService.ExtractTexturesListener;
import paulscode.android.mupen64plusae.task.ExtractTexturesService.LocalBinder;
import paulscode.android.mupen64plusae.util.FileUtil;

@SuppressWarnings({"WeakerAccess", "unused"})
public class ExtractTexturesFragment extends Fragment implements ExtractTexturesListener
{
    public interface OnFinishListener
    {
        /**
         * Will be called once extraction finishes
         */
        void onFinish();
    }

    //Progress dialog for extracting textures
    private ProgressDialog mProgress = null;

    public static class DataViewModel extends ViewModel {

        public DataViewModel() {}

        //Service connection for the progress dialog
        private ServiceConnection mServiceConnection;
        private Context mBoundAppContext;
        private boolean mIsServiceBound = false;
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
        private Uri mTexturesFile = null;
        private boolean mInProgress = false;
        private boolean mNotifyFinishedOnAttach = false;
        ExtractTexturesFragment mCurrentFragment = null;
    }

    DataViewModel mViewModel;

    @Override
    public void onAttach(@NonNull Context context) {
        super.onAttach(context);

        mViewModel = new ViewModelProvider(requireActivity()).get(DataViewModel.class);
        mViewModel.mCurrentFragment = this;

        if (mViewModel.mNotifyFinishedOnAttach) {
            mViewModel.mNotifyFinishedOnAttach = false;
            Activity activity = requireActivity();
            if (activity instanceof OnFinishListener) {
                ((OnFinishListener) activity).onFinish();
            }
        } else if(mViewModel.mInProgress)
        {
            Activity activity = requireActivity();
            CharSequence title = getString(R.string.pathHiResTexturesTask_title);
            CharSequence message = getString(R.string.toast_pleaseWait);
            DocumentFile file = FileUtil.getDocumentFileSingle(activity, mViewModel.mTexturesFile);
            mProgress = new ProgressDialog(mProgress, activity, title, file == null ? "" : file.getName(), message, false);
            mProgress.show();

            if (mViewModel.mBinder != null) {
                mViewModel.mBinder.getService().setExtractTexturesListener(mViewModel.mCurrentFragment);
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
    public void onExtractTexturesFinished()
    {
        final DataViewModel vm = mViewModel;
        if (vm == null) return;

        vm.mMainHandler.post(() -> {
            ExtractTexturesFragment current = vm.mCurrentFragment;
            Activity activity = current != null ? current.getActivity() : null;
            if (activity instanceof OnFinishListener && !activity.isFinishing() && !activity.isDestroyed()) {
                ((OnFinishListener) activity).onFinish();
            } else {
                vm.mNotifyFinishedOnAttach = true;
            }
        });
    }
    
    @Override
    public void onExtractTexturesServiceDestroyed()
    {
        final DataViewModel vm = mViewModel;
        if (vm == null) return;

        vm.mMainHandler.post(() -> {
            vm.mInProgress = false;
            vm.unbindServiceSafely();
            ExtractTexturesFragment current = vm.mCurrentFragment;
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

    public void extractTextures( Uri textureFile )
    {
        if (mViewModel != null) {
            mViewModel.mTexturesFile = textureFile;

            try {
                actuallyExtractTextures(requireActivity());
            } catch (java.lang.IllegalStateException e) {
                e.printStackTrace();
            }
        }
    }
    
    private void actuallyExtractTextures(Activity activity)
    {
        mViewModel.mInProgress = true;
        
        CharSequence title = getString( R.string.pathHiResTexturesTask_title );
        CharSequence message = getString( R.string.toast_pleaseWait );
        DocumentFile file = FileUtil.getDocumentFileSingle(activity, mViewModel.mTexturesFile);
        mProgress = new ProgressDialog( mProgress, activity, title, file == null ? "" : file.getName(), message, false );
        mProgress.show();
        
        mViewModel.unbindServiceSafely();

        /* Defines callbacks for service binding, passed to bindService() */
        mViewModel.mServiceConnection = new ServiceConnection() {
            
            @Override
            public void onServiceConnected(ComponentName className, IBinder service) {

                // We've bound to LocalService, cast the IBinder and get LocalService instance
                mViewModel.mBinder = (LocalBinder) service;
                ExtractTexturesFragment current = mViewModel.mCurrentFragment;
                if (current != null) {
                    ExtractTexturesService extractTexturesService = mViewModel.mBinder.getService();
                    extractTexturesService.setExtractTexturesListener(current);
                }
            }

            @Override
            public void onServiceDisconnected(ComponentName arg0) {
                //Nothing to do here
            }
        };

        // Asynchronously extract textures
        Context appContext = activity.getApplicationContext();
        mViewModel.mBoundAppContext = appContext;
        mViewModel.mIsServiceBound = true;
        ActivityHelper.startExtractTexturesService(appContext, mViewModel.mServiceConnection,
                mViewModel.mTexturesFile);
    }
    
    public boolean IsInProgress()
    {
        return mViewModel != null && mViewModel.mInProgress;
    }
}