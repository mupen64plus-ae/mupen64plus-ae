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
import android.util.Log;

import androidx.annotation.NonNull;
import androidx.documentfile.provider.DocumentFile;
import androidx.fragment.app.Fragment;
import androidx.lifecycle.ViewModel;
import androidx.lifecycle.ViewModelProvider;

import paulscode.android.mupen64plusae.dialog.ProgressDialog;
import paulscode.android.mupen64plusae.persistent.AppData;
import paulscode.android.mupen64plusae.persistent.GlobalPrefs;
import paulscode.android.mupen64plusae.task.CacheRomInfoService;
import paulscode.android.mupen64plusae.task.CacheRomInfoService.CacheRomInfoListener;
import paulscode.android.mupen64plusae.task.CacheRomInfoService.LocalBinder;
import paulscode.android.mupen64plusae.util.FileUtil;

@SuppressWarnings({"WeakerAccess", "unused", "RedundantSuppression"})
public class ScanRomsFragment extends Fragment implements CacheRomInfoListener
{    
    //Progress dialog for ROM scan
    private ProgressDialog mProgress = null;

    public static class DataViewModel extends ViewModel {

        public DataViewModel() { }

        //Service connection for the progress dialog
        ServiceConnection mServiceConnection = null;
        Context mBoundAppContext = null;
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

        AppData mAppData = null;

        GlobalPrefs mGlobalPrefs = null;

        String mSearchUri = null;
        boolean mSearchZips = false;
        boolean mDownloadArt = false;
        boolean mClearGallery = false;
        boolean mSearchSubdirectories = false;
        boolean mSearchSingleFile = false;

        final Handler mMainHandler = new Handler(Looper.getMainLooper());
        boolean mInProgress = false;
        boolean mNotifyFinishedOnAttach = false;

        boolean mScanRomsOnActivityCreated = false;
        ScanRomsFragment mCurrentFragment = null;
    }
    DataViewModel mViewModel;

    @Override
    public void onAttach(@NonNull Context context) {
        super.onAttach(context);

        mViewModel = new ViewModelProvider(requireActivity()).get(ScanRomsFragment.DataViewModel.class);
        mViewModel.mCurrentFragment = this;

        if (mViewModel.mNotifyFinishedOnAttach) {
            mViewModel.mNotifyFinishedOnAttach = false;
            Activity activity = requireActivity();
            if (activity instanceof GalleryActivity) {
                ((GalleryActivity) activity).reloadCacheAndRefreshGrid();
            }
        } else if (mViewModel.mScanRomsOnActivityCreated) {
            mViewModel.mScanRomsOnActivityCreated = false;
            ActuallyRefreshRoms(requireActivity());
        } else if(mViewModel.mInProgress) {
            Activity activity = requireActivity();
            CharSequence title = getString(R.string.scanning_title);
            CharSequence message = getString(R.string.toast_pleaseWait);

            DocumentFile rootDocumentFile = mViewModel.mSearchSingleFile ? FileUtil.getDocumentFileSingle(activity, Uri.parse(mViewModel.mSearchUri)) :
                    FileUtil.getDocumentFileTree(activity, Uri.parse(mViewModel.mSearchUri));
            String text = rootDocumentFile != null ? rootDocumentFile.getName() : "";

            mProgress = new ProgressDialog(mProgress, activity, title, text, message, true);
            mProgress.show();

            if (mViewModel.mBinder != null) {
                CacheRomInfoService cacheRomInfoService = mViewModel.mBinder.getService();
                cacheRomInfoService.SetCacheRomInfoListener(mViewModel.mCurrentFragment);
            }
        }
    }
    
    @Override
    public void onDetach()
    {
        //This can be null if this fragment is never utilized and this will be called on shutdown
        if(mProgress != null) {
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
    public void onCacheRomInfoFinished()
    {
    }
    
    @Override
    public void onCacheRomInfoServiceDestroyed()
    {
        final DataViewModel vm = mViewModel;
        if (vm == null) return;

        vm.mMainHandler.post(() -> {
            vm.mInProgress = false;
            vm.unbindServiceSafely();

            ScanRomsFragment current = vm.mCurrentFragment;
            if (current != null) {
                if (current.mProgress != null) {
                    current.mProgress.dismiss();
                    current.mProgress = null;
                }
                Activity activity = current.getActivity();
                if (activity instanceof GalleryActivity && !activity.isFinishing() && !activity.isDestroyed()) {
                    ((GalleryActivity) activity).reloadCacheAndRefreshGrid();
                } else {
                    vm.mNotifyFinishedOnAttach = true;
                }
            } else {
                vm.mNotifyFinishedOnAttach = true;
            }
        });
    }

    @Override
    public ProgressDialog GetProgressDialog()
    {
        return mProgress;
    }

    public void refreshRoms( String searchUri, boolean searchZips, boolean downloadArt, boolean clearGallery,
        boolean searchSubdirectories, boolean searchSingleFile, AppData appData, GlobalPrefs globalPrefs )
    {
        mViewModel.mSearchUri = searchUri;
        mViewModel.mSearchZips = searchZips;
        mViewModel.mDownloadArt = downloadArt;
        mViewModel.mClearGallery = clearGallery;
        mViewModel.mSearchSubdirectories = searchSubdirectories;
        mViewModel.mSearchSingleFile = searchSingleFile;
        mViewModel.mAppData = appData;
        mViewModel.mGlobalPrefs = globalPrefs;

        try {
            ActuallyRefreshRoms(requireActivity());
        } catch (java.lang.IllegalStateException e) {
            Log.w("ScanRomsFragment", "Activity not created yet, scan later");
            mViewModel.mScanRomsOnActivityCreated = true;
        }
    }
    
    private void ActuallyRefreshRoms(Activity activity)
    {
        mViewModel.mInProgress = true;
        
        CharSequence title = getString( R.string.scanning_title );
        CharSequence message = getString( R.string.toast_pleaseWait );

        DocumentFile rootDocumentFile = mViewModel.mSearchSingleFile ? FileUtil.getDocumentFileSingle(activity, Uri.parse(mViewModel.mSearchUri)) :
                FileUtil.getDocumentFileTree(activity, Uri.parse(mViewModel.mSearchUri));

        String text = rootDocumentFile != null ? rootDocumentFile.getName() : "";
        mProgress = new ProgressDialog( mProgress, activity, title, text, message, true );
        mProgress.show();
        
        mViewModel.unbindServiceSafely();

        /* Defines callbacks for service binding, passed to bindService() */
        mViewModel.mServiceConnection = new ServiceConnection() {
            
            @Override
            public void onServiceConnected(ComponentName className, IBinder service) {
                // We've bound to LocalService, cast the IBinder and get LocalService instance
                mViewModel.mBinder = (LocalBinder) service;
                ScanRomsFragment current = mViewModel.mCurrentFragment;
                if (current != null) {
                    CacheRomInfoService cacheRomInfoService = mViewModel.mBinder.getService();
                    cacheRomInfoService.SetCacheRomInfoListener(current);
                }
            }

            @Override
            public void onServiceDisconnected(ComponentName arg0) {
                //Nothing to do here
            }
        };

        // Asynchronously search for ROMs
        Context appContext = activity.getApplicationContext();
        mViewModel.mBoundAppContext = appContext;
        mViewModel.mIsServiceBound = true;
        ActivityHelper.startCacheRomInfoService(appContext, mViewModel.mServiceConnection,
                mViewModel.mSearchUri, mViewModel.mAppData.mupen64plus_ini, mViewModel.mGlobalPrefs.romInfoCacheCfg,
                mViewModel.mGlobalPrefs.coverArtDir, mViewModel.mSearchZips,
                mViewModel.mDownloadArt, mViewModel.mClearGallery, mViewModel.mSearchSubdirectories, mViewModel.mSearchSingleFile);
    }
    
    public boolean IsInProgress()
    {
        return mViewModel.mInProgress;
    }
}