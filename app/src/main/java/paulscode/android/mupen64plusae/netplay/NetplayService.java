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
package paulscode.android.mupen64plusae.netplay;

import android.app.ForegroundServiceStartNotAllowedException;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.net.ConnectivityManager;
import android.net.LinkProperties;
import android.net.Network;
import android.net.RouteInfo;
import android.os.Binder;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.IBinder;
import android.os.Looper;
import android.os.Message;
import android.os.Process;
import android.util.Log;

import androidx.annotation.NonNull;
import androidx.core.app.NotificationCompat;

import com.sun.jna.Native;

import paulscode.android.mupen64plusae.R;

import java.net.Inet4Address;
import java.net.InetAddress;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

import paulscode.android.mupen64plusae.netplay.room.RelayHostBridge;
import paulscode.android.mupen64plusae.persistent.AppData;
import paulscode.android.mupen64plusae.persistent.GlobalPrefs;
import paulscode.android.mupen64plusae.util.DeviceUtil;

@SuppressWarnings("FieldCanBeLocal")
public class NetplayService extends Service
{
    public interface NetplayServiceListener
    {
        /**
         * Will be called once a tcp server port is obtained
         * @param port The port that was obtained
         */
        void onPortObtained(int port);

        /**
         * Called when a desync is detected
         * @param vi VI in which de-sync occurred
         */
        void onDesync(int vi);

        /**
         * Will be called once the service finishes
         */
        void onFinish();

        /**
         * Callback when a UDP port has been mapped
         * @param tcpPort1 Port for room server
         * @param tcpPort2 Port for TCP netplay server
         * @param udpPort2 Port for UDP netplay server
         */
        void onUpnpPortsObtained(int tcpPort1, int tcpPort2, int udpPort2);
    }

    private static final String TAG = "NetplayService";

    public static final String SERVICE_QUIT = "M64P_NETPLAY_SERVICE_QUIT";

    private GlobalPrefs mGlobalPrefs = null;

    private int mStartId;
    private int mStartedId = -1;
    private HandlerThread mHandlerThread;
    private Looper mServiceLooper;
    private ServiceHandler mServiceHandler;
    private volatile boolean mRunning = false;
    private volatile boolean mIsForeground = false;
    private UdpServer mUdpServer;
    private TcpServer mTcpServer;
    private volatile NetplayServiceListener mNetplayServiceListener;
    private boolean mPortMappingEnabled = false;
    private int mRoomPort = -1;
    private final MiniUpnpLibrary mMiniUpnpLibrary = Native.load("miniupnp-bridge", MiniUpnpLibrary.class);
    private final Object mUpnpSyncObject = new Object();
    private final Set<Integer> mPendingExpectedRegIds = new HashSet<>();
    private volatile boolean mShuttingDown = false;
    private volatile RelayHostBridge mRelayHostBridge = null;

    // Set to true if we are currently using UPnP for port forwarding false if we are using NAT-PMP
    private boolean mUsingUpnp = true;

    private final IBinder mBinder = new LocalBinder();

    private final static int ONGOING_NOTIFICATION_ID = 5;
    private final static String NOTIFICATION_CHANNEL_ID = "NetplayServiceChannel";

    /**
     * Class used for the client Binder.  Because we know this service always
     * runs in the same process as its clients, we don't need to deal with IPC.
     */
    public class LocalBinder extends Binder
    {
        public NetplayService getService()
        {
            // Return this instance of this class so clients can call public methods
            return NetplayService.this;
        }
    }

    // Handler that receives messages from the thread
    private final class ServiceHandler extends Handler
    {
        ServiceHandler(Looper looper)
        {
            super(looper);
        }
        
        @Override
        public void handleMessage(@NonNull Message msg)
        {
            // Run at higher priority to try to prevent skips
            android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_AUDIO);

            final int bufferTarget = 2;
            mUdpServer = new UdpServer(bufferTarget, vi -> {
                NetplayServiceListener listener = mNetplayServiceListener;
                if (listener != null) {
                    listener.onDesync(vi);
                }
            });
            mTcpServer = new TcpServer(bufferTarget, mUdpServer);

            Log.i(TAG, "Netplay service started");

            AppData appData = new AppData(getApplicationContext());
            mGlobalPrefs = new GlobalPrefs(getApplicationContext(), appData);
            int preferredPort = mGlobalPrefs.useUpnpToMapNetplayPorts ? 0 : mGlobalPrefs.netplayServerUdpTcpPort;

            int tcpPort = bindMatchingTcpUdpPorts(preferredPort);
            if (tcpPort > 0) {
                synchronized (mPendingExpectedRegIds) {
                    for (Integer regId : mPendingExpectedRegIds) {
                        mTcpServer.addExpectedPlayer(regId);
                    }
                    mPendingExpectedRegIds.clear();
                }
                mTcpServer.startAcceptLoop();

                NetplayServiceListener listener = mNetplayServiceListener;
                if (listener != null) {
                    listener.onPortObtained(tcpPort);
                }

                mUdpServer.waitForServerToEnd();
                mTcpServer.waitForServerToEnd();
            } else {
                Log.e(TAG, "Failed to bind matching TCP/UDP server ports");
            }

            Log.i(TAG, "Netplay service finished");
            mRunning = false;

            NetplayServiceListener finishListener = mNetplayServiceListener;
            mNetplayServiceListener = null;
            if (finishListener != null) {
                finishListener.onFinish();
            }

            synchronized (mUpnpSyncObject) {
                mShuttingDown = true;
                stopRelayHostBridge();
                Log.i(TAG, "Shutting down ports");

                if (mUsingUpnp) {
                    mMiniUpnpLibrary.UPnPShutdown();
                } else {
                    mMiniUpnpLibrary.NATPMP_Shutdown();
                }
            }

            mIsForeground = false;
            stopForeground(STOP_FOREGROUND_REMOVE);
            stopSelf(msg.arg1);
        }
    }

    public void initChannels(Context context)
    {
        NotificationManager notificationManager =
                (NotificationManager) context.getSystemService(Context.NOTIFICATION_SERVICE);

        if (notificationManager != null) {
            NotificationChannel channel = new NotificationChannel(NOTIFICATION_CHANNEL_ID,
                    getString(R.string.netplay_running_title), NotificationManager.IMPORTANCE_LOW);
            channel.enableVibration(false);
            channel.setSound(null,null);

            notificationManager.createNotificationChannel(channel);
        }
    }

    @Override
    public void onCreate()
    {
        // Start up the thread running the service.  Note that we create a
        // separate thread because the service normally runs in the process's
        // main thread, which we don't want to block.  We also make it
        // background priority so CPU-intensive work will not disrupt our UI.
        mHandlerThread = new HandlerThread("NetplayService",
              Process.THREAD_PRIORITY_BACKGROUND);
        mHandlerThread.start();

        // Get the HandlerThread's Looper and use it for our Handler
        mServiceLooper = mHandlerThread.getLooper();
        mServiceHandler = new ServiceHandler(mServiceLooper);
    }

    private void promoteToForeground()
    {
        if (mIsForeground) {
            return;
        }

        Intent stopIntent = new Intent(this, NetplayService.class);
        stopIntent.setAction(SERVICE_QUIT);
        PendingIntent stopPendingIntent = PendingIntent.getService(this, 1, stopIntent,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);

        //Show the notification
        initChannels(getApplicationContext());
        NotificationCompat.Builder builder =
          new NotificationCompat.Builder(this, NOTIFICATION_CHANNEL_ID).setSmallIcon(R.drawable.icon)
          .setContentTitle(getString(R.string.netplay_running_title))
                  .setPriority(NotificationCompat.PRIORITY_HIGH)
                .addAction(R.drawable.ic_box, getString(R.string.inputMapActivity_stop), stopPendingIntent);
        try {
            startForeground(ONGOING_NOTIFICATION_ID, builder.build());
            mIsForeground = true;
        } catch (IllegalStateException e) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
                    && e instanceof ForegroundServiceStartNotAllowedException) {
                Log.w(TAG, "Unable to start foreground service from background", e);
                stopSelf();
            } else {
                throw e;
            }
        }
    }

        @Override
    public int onStartCommand(Intent intent, int flags, int startId)
    {

        Log.i("NetplayService", "onStartCommand");

        if(intent != null)
        {
            String action = intent.getAction();
            boolean quitMessage = action != null && action.equals(SERVICE_QUIT);

            if (quitMessage) {
                //Stop the service immediately
                stopServers();
                return START_NOT_STICKY;
            }
        }

        mStartId = startId;
        promoteToForeground();

        // Don't restart service if killed
        return START_NOT_STICKY;
    }

    @Override
    public void onTaskRemoved(Intent rootIntent)
    {
        Log.i(TAG, "onTaskRemoved");
        super.onTaskRemoved(rootIntent);
        stopServers();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return mBinder;
    }

    public void startListening(NetplayServiceListener netplayServiceListener)
    {
        mNetplayServiceListener = netplayServiceListener;

        if (!mRunning && !mShuttingDown && mStartedId != mStartId) {
            mStartedId = mStartId;
            // For each start request, send a message to start a job and deliver the
            // start ID so we know which request we're stopping when we finish the job
            Message msg = mServiceHandler.obtainMessage();
            msg.arg1 = mStartId;
            mServiceHandler.sendMessage(msg);

            mRunning = true;
        }
    }

    public void clearListener(NetplayServiceListener listener)
    {
        if (mNetplayServiceListener == listener) {
            mNetplayServiceListener = null;
        }
    }

    public void setRelayHostBridge(RelayHostBridge bridge)
    {
        RelayHostBridge old = mRelayHostBridge;
        mRelayHostBridge = bridge;
        if (old != null && old != bridge) {
            old.stop();
        }
    }

    public void addExpectedPlayer(int regId)
    {
        if (regId == 0) {
            return;
        }
        synchronized (mPendingExpectedRegIds) {
            if (mTcpServer != null) {
                mTcpServer.addExpectedPlayer(regId);
            } else {
                mPendingExpectedRegIds.add(regId);
            }
        }
    }

    public void removeExpectedPlayer(int regId)
    {
        if (regId == 0) {
            return;
        }
        synchronized (mPendingExpectedRegIds) {
            mPendingExpectedRegIds.remove(regId);
            if (mTcpServer != null) {
                mTcpServer.removeExpectedPlayer(regId);
            }
        }
    }

    private int bindMatchingTcpUdpPorts(int preferredPort)
    {
        if (preferredPort > 0) {
            if (mTcpServer.bindPort(preferredPort)) {
                int boundPort = mTcpServer.getPort();
                if (boundPort > 0 && mUdpServer.setPort(boundPort)) {
                    return boundPort;
                }
                Log.w(TAG, "UDP port " + boundPort + " unavailable; retrying with ephemeral port");
                mTcpServer.closeSocket();
            }
        }

        final int maxAttempts = 16;
        for (int attempt = 0; attempt < maxAttempts && !mShuttingDown; ++attempt) {
            if (!mTcpServer.bindPort(0)) {
                continue;
            }
            int candidatePort = mTcpServer.getPort();
            if (candidatePort > 0 && mUdpServer.setPort(candidatePort)) {
                return candidatePort;
            }
            Log.w(TAG, "UDP bind collision on ephemeral port " + candidatePort + " (attempt " + (attempt + 1) + ")");
            mTcpServer.closeSocket();
        }
        return -1;
    }

    private void stopRelayHostBridge()
    {
        RelayHostBridge bridge = mRelayHostBridge;
        mRelayHostBridge = null;
        if (bridge != null) {
            bridge.stop();
        }
    }

    @SuppressWarnings({"deprecation", "RedundantSuppression"})
    public void stopServers()
    {
        Log.i("NetplayService", "Stopping netplay service");

        synchronized (mUpnpSyncObject) {
            mShuttingDown = true;
        }

        stopRelayHostBridge();

        if (mUdpServer != null) {
            mUdpServer.stopServer();
        }

        if (mTcpServer != null) {
            mTcpServer.stopServer();
        }

        mIsForeground = false;
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf(mStartId);
    }

    public void mapPorts(int roomPort)
    {
        if (mGlobalPrefs == null) {
            AppData appData = new AppData(getApplicationContext());
            mGlobalPrefs = new GlobalPrefs(getApplicationContext(), appData);
        }

        if (!mPortMappingEnabled && mGlobalPrefs.useUpnpToMapNetplayPorts) {
            mPortMappingEnabled = true;
            mRoomPort = roomPort;

            Thread mappingThread = new Thread(this::mapPorts);
            mappingThread.setDaemon(true);
            mappingThread.start();
        }

        if (!mGlobalPrefs.useUpnpToMapNetplayPorts) {
            NetplayServiceListener listener = mNetplayServiceListener;
            if (listener != null) {
                listener.onUpnpPortsObtained(mGlobalPrefs.netplayRoomTcpPort,
                        mGlobalPrefs.netplayServerUdpTcpPort, mGlobalPrefs.netplayServerUdpTcpPort);
            }
        }
    }

    private boolean mapPortsUpnp()
    {
        int tcpPort = mTcpServer != null ? mTcpServer.getPort() : -1;
        if (tcpPort <= 0) {
            return false;
        }
        mUsingUpnp = true;

        mMiniUpnpLibrary.UPnPInit(2000);
        if (!mMiniUpnpLibrary.UPnP_Add("TCP","M64Plus Room", mRoomPort, mRoomPort)) {
            return false;
        }
        if (!mMiniUpnpLibrary.UPnP_Add("TCP", "M64Plus Core TCP", tcpPort, tcpPort)) {
            return false;
        }
        return mMiniUpnpLibrary.UPnP_Add("UDP", "M64Plus Core UDP", tcpPort, tcpPort);
    }

    private boolean mapPortsNatPmp(int gatewayAddress, int[] outPorts)
    {
        int tcpPort = mTcpServer != null ? mTcpServer.getPort() : -1;
        if (tcpPort <= 0) {
            return false;
        }
        mUsingUpnp = false;

        mMiniUpnpLibrary.NATPMP_Init(gatewayAddress);
        boolean port1Success = mMiniUpnpLibrary.NATPMP_Add("TCP", mRoomPort, mRoomPort);
        boolean port2Success = port1Success && mMiniUpnpLibrary.NATPMP_Add("TCP", tcpPort, tcpPort);
        boolean port3Success = port2Success && mMiniUpnpLibrary.NATPMP_Add("UDP", tcpPort, tcpPort);

        if (port1Success && port2Success && port3Success) {
            int extRoom = mMiniUpnpLibrary.NATPMP_GetExternalPort("TCP", mRoomPort);
            int extTcp = mMiniUpnpLibrary.NATPMP_GetExternalPort("TCP", tcpPort);
            int extUdp = mMiniUpnpLibrary.NATPMP_GetExternalPort("UDP", tcpPort);
            outPorts[0] = extRoom > 0 ? extRoom : mRoomPort;
            outPorts[1] = extTcp > 0 ? extTcp : tcpPort;
            outPorts[2] = extUdp > 0 ? extUdp : tcpPort;
            return true;
        }

        // Clean up partial NAT-PMP state before falling back to UPnP
        mMiniUpnpLibrary.NATPMP_Shutdown();
        return false;
    }

    private void actuallyMapPorts(int gatewayAddress)
    {
        int tcpPort = mTcpServer != null ? mTcpServer.getPort() : -1;
        int[] mappedPorts = new int[] { mRoomPort, tcpPort, tcpPort };
        boolean success = false;

        if (!DeviceUtil.hasLocalNetworkPermission(getApplicationContext())) {
            Log.i(TAG, "ACCESS_LOCAL_NETWORK not granted; skipping NAT-PMP/UPnP and using online fallback");
        } else {
            if (gatewayAddress != 0) {
                success = mapPortsNatPmp(gatewayAddress, mappedPorts);
            }

            if (!success) {
                if (gatewayAddress != 0) {
                    Log.w(TAG, "NAT-PMP port forwarding failed, trying UPnP");
                }
                success = mapPortsUpnp();
                if (success && mTcpServer != null) {
                    mappedPorts[0] = mRoomPort;
                    mappedPorts[1] = mTcpServer.getPort();
                    mappedPorts[2] = mTcpServer.getPort();
                }
            }
        }

        NetplayServiceListener listener = mNetplayServiceListener;
        if (listener == null || mShuttingDown) {
            return;
        }

        if (success && mTcpServer != null) {
            listener.onUpnpPortsObtained(mappedPorts[0], mappedPorts[1], mappedPorts[2]);
        } else {
            Log.i(TAG, "IPv4 UPnP/NAT-PMP port forwarding unavailable; delegating to direct IPv6 / relay fallback");
            mPortMappingEnabled = false;
            listener.onUpnpPortsObtained(-1, -1, -1);
        }
    }

    private static int extractIpv4Gateway(LinkProperties linkProperties)
    {
        if (linkProperties == null) {
            return 0;
        }
        List<RouteInfo> routes = linkProperties.getRoutes();
        for (RouteInfo route : routes) {
            InetAddress gatewayAddress = route.getGateway();
            if (gatewayAddress instanceof Inet4Address) {
                byte[] addressBytes = gatewayAddress.getAddress();
                if (addressBytes != null && addressBytes.length == 4) {
                    ByteBuffer addressBuffer = ByteBuffer.wrap(addressBytes);
                    addressBuffer.order(ByteOrder.LITTLE_ENDIAN);
                    int addressInt = addressBuffer.getInt();
                    if (addressInt != 0) {
                        Log.i(TAG, "Received IPv4 gateway address=" + gatewayAddress);
                        return addressInt;
                    }
                }
            }
        }
        return 0;
    }

    private void mapPorts()
    {
        final ConnectivityManager connectivityManager;
        synchronized (mUpnpSyncObject) {
            if (mShuttingDown) {
                return;
            }
            connectivityManager = (ConnectivityManager) getSystemService(Context.CONNECTIVITY_SERVICE);
            if (connectivityManager == null) {
                actuallyMapPorts(0);
                return;
            }
        }

        // Check the active network directly (works for Wi-Fi, Ethernet, IPv6-only, and cellular)
        Network activeNetwork = connectivityManager.getActiveNetwork();
        if (activeNetwork != null) {
            LinkProperties linkProperties = connectivityManager.getLinkProperties(activeNetwork);
            int gatewayInt = extractIpv4Gateway(linkProperties);
            actuallyMapPorts(gatewayInt);
            return;
        }

        // No active network available right now; report immediately instead of hanging indefinitely
        Log.w(TAG, "No active network available for port mapping");
        mPortMappingEnabled = false;
        NetplayServiceListener listener = mNetplayServiceListener;
        if (listener != null && !mShuttingDown) {
            listener.onUpnpPortsObtained(-1, -1, -1);
        }
    }

    @Override
    public void onDestroy()
    {
        synchronized (mUpnpSyncObject) {
            mShuttingDown = true;
        }
        stopRelayHostBridge();
        mNetplayServiceListener = null;
        if (mHandlerThread != null) {
            mHandlerThread.quitSafely();
            mHandlerThread = null;
        }
        mIsForeground = false;
        stopForeground(STOP_FOREGROUND_REMOVE);
    }
}
