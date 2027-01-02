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

package paulscode.android.mupen64plusae.netplay;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.Log;

import androidx.annotation.NonNull;
import androidx.fragment.app.Fragment;
import androidx.lifecycle.ViewModel;
import androidx.lifecycle.ViewModelProvider;

import paulscode.android.mupen64plusae.R;
import paulscode.android.mupen64plusae.netplay.room.RelayHostBridge;
import paulscode.android.mupen64plusae.util.Notifier;

@SuppressWarnings({"unused", "WeakerAccess", "RedundantSuppression"})
public class NetplayFragment extends Fragment implements NetplayService.NetplayServiceListener
{
    public interface NetplayListener {
        /**
         * Called once a port is obtained
         * @param port Obtained port number
         */
        void onPortObtained(int port);

        /**
         * Callback when a UDP port has been mapped
         * @param tcpPort1 Port for room server
         * @param tcpPort2 Port for TCP netplay server
         * @param udpPort2 Port for UDP netplay server
         */
        void onUpnpPortsObtained(int tcpPort1, int tcpPort2, int udpPort2);
    }

    public static class DataViewModel extends ViewModel {

        public DataViewModel() {}

        //Service connection for the progress dialog
        private ServiceConnection mServiceConnection;
        private Context mBoundAppContext;
        private boolean mIsServiceBound = false;
        private NetplayService.LocalBinder mNetplayServiceBinder;

        void unbindServiceSafely() {
            if (mIsServiceBound && mBoundAppContext != null && mServiceConnection != null) {
                mIsServiceBound = false;
                try {
                    mBoundAppContext.unbindService(mServiceConnection);
                } catch (IllegalArgumentException ignored) {
                }
                mServiceConnection = null;
                mNetplayServiceBinder = null;
                mBoundAppContext = null;
            }
        }

        @Override
        protected void onCleared() {
            super.onCleared();
            unbindServiceSafely();
        }

        final Handler mMainHandler = new Handler(Looper.getMainLooper());
        private boolean mIsNetplayRunning = false;
        private NetplayFragment mCurrentFragment = null;
    }

    DataViewModel mViewModel;

    public void startNetplayServer()
    {
        try {
            actuallyStartNetplayService(requireActivity());
        } catch (IllegalStateException e) {
            e.printStackTrace();
        }
    }

    public void mapPorts(int roomPort)
    {
        if (mViewModel != null && mViewModel.mNetplayServiceBinder != null) {
            mViewModel.mNetplayServiceBinder.getService().mapPorts(roomPort);
        }
    }

    public void setRelayHostBridge(RelayHostBridge bridge)
    {
        if (mViewModel != null && mViewModel.mNetplayServiceBinder != null) {
            mViewModel.mNetplayServiceBinder.getService().setRelayHostBridge(bridge);
        }
    }

    public void addExpectedPlayer(int regId)
    {
        if (mViewModel != null && mViewModel.mNetplayServiceBinder != null) {
            mViewModel.mNetplayServiceBinder.getService().addExpectedPlayer(regId);
        }
    }

    public void removeExpectedPlayer(int regId)
    {
        if (mViewModel != null && mViewModel.mNetplayServiceBinder != null) {
            mViewModel.mNetplayServiceBinder.getService().removeExpectedPlayer(regId);
        }
    }

    public boolean isNetplayStarted()
    {
        return mViewModel != null && mViewModel.mIsNetplayRunning;
    }
    
    private void actuallyStartNetplayService(Activity activity)
    {
        /* Defines callbacks for service binding, passed to bindService() */
        mViewModel.mServiceConnection = new ServiceConnection() {
            
            @Override
            public void onServiceConnected(ComponentName className, IBinder service) {
                mViewModel.mNetplayServiceBinder = (NetplayService.LocalBinder) service;
                NetplayFragment current = mViewModel.mCurrentFragment;
                if (current != null) {
                    mViewModel.mNetplayServiceBinder.getService().startListening(current);
                }
            }

            @Override
            public void onServiceDisconnected(ComponentName arg0) {
                //Nothing to do here
                Log.i("NetplayFragment", "Netplay servic has been unbound");
            }
        };

        Context appContext = activity.getApplicationContext();
        Intent intent = new Intent(appContext, NetplayService.class);
        appContext.startService(intent);
        mViewModel.mBoundAppContext = appContext;
        mViewModel.mIsServiceBound = true;
        appContext.bindService(intent, mViewModel.mServiceConnection, 0);

        mViewModel.mIsNetplayRunning = true;
    }

    @Override
    public void onPortObtained(int port) {
        final DataViewModel vm = mViewModel;
        if (vm == null) return;

        vm.mMainHandler.post(() -> {
            NetplayFragment current = vm.mCurrentFragment;
            Activity activity = current != null ? current.getActivity() : null;
            if (activity instanceof NetplayListener && !activity.isFinishing() && !activity.isDestroyed()) {
                ((NetplayListener) activity).onPortObtained(port);
            }
        });
    }

    @Override
    public void onDesync(int vi) {
        final DataViewModel vm = mViewModel;
        if (vm == null) return;

        vm.mMainHandler.post(() -> {
            NetplayFragment current = vm.mCurrentFragment;
            Activity activity = current != null ? current.getActivity() : null;
            if (activity != null && !activity.isFinishing() && !activity.isDestroyed()) {
                Notifier.showToast(activity, R.string.netplay_toastDesyncDetected);
            }
        });
    }

    @Override
    public void onFinish() {
        final DataViewModel vm = mViewModel;
        if (vm == null) return;

        vm.mMainHandler.post(() -> {
            if (vm.mNetplayServiceBinder != null) {
                vm.mNetplayServiceBinder.getService().stopServers();
            }

            Context appContext = vm.mBoundAppContext;
            vm.unbindServiceSafely();
            vm.mIsNetplayRunning = false;

            if (appContext != null) {
                Intent intent = new Intent(appContext, NetplayService.class);
                appContext.stopService(intent);
            }
        });
    }

    @Override
    /*
     * Callback when a UDP port has been mapped
     * @param tcpPort1 Port for room server
     * @param tcpPort2 Port for TCP netplay server
     * @param udpPort2 Port for UDP netplay server
     */
    public void onUpnpPortsObtained(int tcpPort1, int tcpPort2, int udpPort2)
    {
        final DataViewModel vm = mViewModel;
        if (vm == null) return;

        vm.mMainHandler.post(() -> {
            NetplayFragment current = vm.mCurrentFragment;
            Activity activity = current != null ? current.getActivity() : null;
            if (activity instanceof NetplayListener && !activity.isFinishing() && !activity.isDestroyed()) {
                ((NetplayListener) activity).onUpnpPortsObtained(tcpPort1, tcpPort2, udpPort2);
            }
        });
    }

    @Override
    public void onAttach(@NonNull Context context) {
        super.onAttach(context);

        mViewModel = new ViewModelProvider(requireActivity()).get(DataViewModel.class);
        mViewModel.mCurrentFragment = this;

        if (!mViewModel.mIsNetplayRunning) {
            startNetplayServer();
        }

        if (mViewModel.mNetplayServiceBinder != null) {
            mViewModel.mNetplayServiceBinder.getService().startListening(mViewModel.mCurrentFragment);
        }
    }

    @Override
    public void onDetach() {
        if (mViewModel != null) {
            if (mViewModel.mNetplayServiceBinder != null) {
                mViewModel.mNetplayServiceBinder.getService().clearListener(this);
            }
            if (mViewModel.mCurrentFragment == this) {
                mViewModel.mCurrentFragment = null;
            }
        }
        super.onDetach();
    }
}