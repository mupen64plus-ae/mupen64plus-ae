/*
 * Mupen64PlusAE, an N64 emulator for the Android platform
 * <p>
 * Copyright (C) 2015 Paul Lamb
 * <p>
 * This file is part of Mupen64PlusAE.
 * <p>
 * Mupen64PlusAE is free software: you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 * <p>
 * Mupen64PlusAE is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 * <p>
 * You should have received a copy of the GNU General Public License along with Mupen64PlusAE. If
 * not, see <http://www.gnu.org/licenses/>.
 * <p>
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

import java.util.ArrayList;

import paulscode.android.mupen64plusae.dialog.ProgressDialog;
import paulscode.android.mupen64plusae.task.DeleteFilesService;
import paulscode.android.mupen64plusae.task.DeleteFilesService.DeleteFilesListener;
import paulscode.android.mupen64plusae.task.DeleteFilesService.LocalBinder;

@SuppressWarnings({"WeakerAccess", "unused", "RedundantSuppression"})
public class DeleteFilesFragment extends Fragment implements DeleteFilesListener {

    public interface DeleteFilesFinishedListener {
        //This is called once the ROM scan is finished
        void onDeleteFilesFinished();
    }

    //Progress dialog for delete files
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
        private ArrayList<String> mDeleteFilesPath = new ArrayList<>();
        private ArrayList<String> mFilter = new ArrayList<>();
        private String mFlatGameDataDir = null;
        private String mGameDataSubdir = null;
        private String mRomGoodName = null;
        private String mRomHeaderName = null;
        private String mRomMd5 = null;
        private Uri mExternalTreeUri = null;
        private boolean mInProgress = false;
        private boolean mNotifyFinishedOnAttach = false;
        DeleteFilesFragment mCurrentFragment = null;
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
            if (activity instanceof DeleteFilesFinishedListener) {
                ((DeleteFilesFinishedListener) activity).onDeleteFilesFinished();
            }
        } else if (mViewModel.mInProgress) {
            if (mViewModel.mBinder != null && mViewModel.mBinder.getService().isFinished()) {
                mViewModel.mInProgress = false;
                mViewModel.unbindServiceSafely();
                Activity activity = requireActivity();
                if (activity instanceof DeleteFilesFinishedListener) {
                    ((DeleteFilesFinishedListener) activity).onDeleteFilesFinished();
                }
                return;
            }
            Activity activity = requireActivity();
            CharSequence title = getString(R.string.pathDeletingFilesTask_title);
            CharSequence message = getString(R.string.toast_pleaseWait);

            mProgress = new ProgressDialog(mProgress, activity, title, "", message, false);
            mProgress.show();

            if (mViewModel.mBinder != null) {
                mViewModel.mBinder.getService().setDeleteFilesListener(mViewModel.mCurrentFragment);
            }
        }
    }

    @Override
    public void onDetach() {
        //This can be null if this fragment is never utilized and this will be called on shutdown
        if (mProgress != null) {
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
    public void onDeleteFilesFinished() {
        final DataViewModel vm = mViewModel;
        if (vm == null) return;

        vm.mMainHandler.post(() -> {
            DeleteFilesFragment current = vm.mCurrentFragment;
            Activity activity = current != null ? current.getActivity() : null;
            if (activity instanceof DeleteFilesFinishedListener && !activity.isFinishing() && !activity.isDestroyed()) {
                ((DeleteFilesFinishedListener) activity).onDeleteFilesFinished();
            } else {
                vm.mNotifyFinishedOnAttach = true;
            }
        });
    }

    @Override
    public void onDeleteFilesServiceDestroyed() {
        final DataViewModel vm = mViewModel;
        if (vm == null) return;

        vm.mMainHandler.post(() -> {
            vm.mInProgress = false;
            vm.unbindServiceSafely();
            DeleteFilesFragment current = vm.mCurrentFragment;
            if (current != null && current.mProgress != null) {
                current.mProgress.dismiss();
                current.mProgress = null;
            }
        });
    }

    @Override
    public ProgressDialog GetProgressDialog() {
        return mProgress;
    }

    public void deleteFiles(ArrayList<String> deletePath, ArrayList<String> filter) throws RuntimeException
    {
        mViewModel.mDeleteFilesPath = deletePath;
        mViewModel.mFilter = filter;
        mViewModel.mFlatGameDataDir = null;
        mViewModel.mGameDataSubdir = null;
        mViewModel.mRomGoodName = null;
        mViewModel.mRomHeaderName = null;
        mViewModel.mRomMd5 = null;
        mViewModel.mExternalTreeUri = null;

        if (deletePath.size() != filter.size()) {
            throw new RuntimeException("Both arrays must be the same size");
        }
        try {
            actuallyDeleteFiles(requireActivity());
        } catch (java.lang.IllegalStateException e) {
            e.printStackTrace();
        }
    }

    public void deleteGameData(String gameDataDir, String flatGameDataDir, String gameDataSubdir,
            String romGoodName, String romHeaderName, String romMd5, Uri externalTreeUri)
    {
        ArrayList<String> deletePath = new ArrayList<>();
        ArrayList<String> filter = new ArrayList<>();
        if (gameDataDir != null) {
            deletePath.add(gameDataDir);
            filter.add("");
        }

        mViewModel.mDeleteFilesPath = deletePath;
        mViewModel.mFilter = filter;
        mViewModel.mFlatGameDataDir = flatGameDataDir;
        mViewModel.mGameDataSubdir = gameDataSubdir;
        mViewModel.mRomGoodName = romGoodName;
        mViewModel.mRomHeaderName = romHeaderName;
        mViewModel.mRomMd5 = romMd5;
        mViewModel.mExternalTreeUri = externalTreeUri;

        try {
            actuallyDeleteFiles(requireActivity());
        } catch (java.lang.IllegalStateException e) {
            e.printStackTrace();
        }
    }

    private void actuallyDeleteFiles(Activity activity) {
        mViewModel.mInProgress = true;

        CharSequence title = getString(R.string.pathDeletingFilesTask_title);
        CharSequence message = getString(R.string.toast_pleaseWait);

        mProgress = new ProgressDialog(mProgress, activity, title, "", message, false);
        mProgress.show();

        mViewModel.unbindServiceSafely();

        // Defines callbacks for service binding, passed to bindService() */
        mViewModel.mServiceConnection = new ServiceConnection() {

            @Override
            public void onServiceConnected(ComponentName className, IBinder service) {

                // We've bound to LocalService, cast the IBinder and get LocalService instance
                mViewModel.mBinder = (LocalBinder) service;
                DeleteFilesFragment current = mViewModel.mCurrentFragment;
                if (current != null) {
                    DeleteFilesService deleteFilesService = mViewModel.mBinder.getService();
                    deleteFilesService.setDeleteFilesListener(current);
                }
            }

            @Override
            public void onServiceDisconnected(ComponentName arg0) {
                //Nothing to do here
            }
        };

        // Asynchronously delete files
        Context appContext = activity.getApplicationContext();
        mViewModel.mBoundAppContext = appContext;
        mViewModel.mIsServiceBound = true;
        ActivityHelper.startDeleteFilesService(appContext, mViewModel.mServiceConnection,
                mViewModel.mDeleteFilesPath, mViewModel.mFilter,
                mViewModel.mFlatGameDataDir, mViewModel.mGameDataSubdir,
                mViewModel.mRomGoodName, mViewModel.mRomHeaderName, mViewModel.mRomMd5,
                mViewModel.mExternalTreeUri);
    }

    public boolean IsInProgress() {
        return mViewModel != null && mViewModel.mInProgress;
    }
}