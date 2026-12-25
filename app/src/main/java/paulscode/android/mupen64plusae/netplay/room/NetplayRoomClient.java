package paulscode.android.mupen64plusae.netplay.room;

import android.content.Context;
import android.net.nsd.NsdManager;
import android.net.nsd.NsdServiceInfo;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.util.Log;

import androidx.annotation.NonNull;
import androidx.annotation.RequiresApi;

import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.UnknownHostException;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

import paulscode.android.mupen64plusae.util.Utility;

public class NetplayRoomClient {

    static final String TAG = "NetplayRoomClient";

    public interface OnServerFound
    {
        /**
         * Called when a valid server is
         * @param netplayVersion Server netplay version
         * @param serverId Server ID
         * @param serverName Server name
         * @param romMd5 Rom MD5
         */
        void onValidServerFound(int netplayVersion, int serverId, String serverName, String romMd5);

        /**
         * Called when server responds with registration information
         * @param regId Registration id
         * @param player Player number
         * @param videoPlugin Video plugin
         * @param rspPlugin RSP plugin
         * @param address Host address
         * @param port Host port
         */
        void onServerRegistration(int regId, int player, String videoPlugin, String rspPlugin, InetAddress address, int port);

        /**
         * Called when the server starts the game
         */
        void onServerStart();
    }

    // Broadcast service through NSD
    private final NsdManager mNsdManager;

    // NSD discovery listener
    private NsdManager.DiscoveryListener mDiscoveryListener;

    private final WifiManager.MulticastLock mMulticastLock;

    // Device name
    private final String mDeviceName;

    // List of found servers
    private final ArrayList<NetplayRoomServerHandler> mClients = new ArrayList<>();

    // Pending API 34+ service info callback cleanups
    private final ArrayList<Runnable> mServiceInfoCleanups = new ArrayList<>();

    private final OnServerFound mOnServerData;

    @SuppressWarnings("deprecation")
    class ResolveListener implements NsdManager.ResolveListener {

        @Override
        public void onResolveFailed(NsdServiceInfo serviceInfo, int errorCode) {
            // Called when the resolve fails. Use the error code to debug.
            Log.e(TAG, "Resolve failed: " + errorCode);
        }

        @Override
        public void onServiceResolved(NsdServiceInfo serviceInfo) {
            InetAddress host = serviceInfo.getHost();
            if (host == null) {
                Log.e(TAG, "Resolve Succeeded but host is null");
                return;
            }
            Log.i(TAG, "Resolve Succeeded. host=" + host.getHostAddress() +
                    " port=" + serviceInfo.getPort());
            connectToServer(host, serviceInfo.getPort());
        }
    }

    @RequiresApi(Build.VERSION_CODES.UPSIDE_DOWN_CAKE)
    private void resolveServiceApi34(NsdServiceInfo service) {
        final Runnable[] cleanupHolder = new Runnable[1];
        final AtomicBoolean unregistered = new AtomicBoolean(false);
        NsdManager.ServiceInfoCallback callback = new NsdManager.ServiceInfoCallback() {
            private boolean mResolved = false;

            @Override
            public void onServiceInfoCallbackRegistrationFailed(int errorCode) {
                Log.e(TAG, "Resolve callback registration failed: " + errorCode);
                // NsdManager already removes the listener before invoking this callback.
                unregistered.set(true);
                removeCleanupEntry();
            }

            @Override
            public void onServiceUpdated(@NonNull NsdServiceInfo serviceInfo) {
                if (mResolved) {
                    return;
                }
                List<InetAddress> addresses = serviceInfo.getHostAddresses();
                if (addresses.isEmpty() || serviceInfo.getPort() <= 0) {
                    return;
                }
                InetAddress host = addresses.get(0);
                for (InetAddress candidate : addresses) {
                    if (candidate instanceof Inet4Address) {
                        host = candidate;
                        break;
                    }
                }
                mResolved = true;
                Log.i(TAG, "Resolve Succeeded. host=" + host.getHostAddress() +
                        " port=" + serviceInfo.getPort());
                connectToServer(host, serviceInfo.getPort());
                cleanup();
            }

            @Override
            public void onServiceLost() {
                cleanup();
            }

            @Override
            public void onServiceInfoCallbackUnregistered() {
                unregistered.set(true);
                removeCleanupEntry();
            }

            private void removeCleanupEntry() {
                synchronized (mServiceInfoCleanups) {
                    if (cleanupHolder[0] != null) {
                        mServiceInfoCleanups.remove(cleanupHolder[0]);
                    }
                }
            }

            private void cleanup() {
                Runnable cleanupAction = cleanupHolder[0];
                if (cleanupAction != null) {
                    cleanupAction.run();
                }
            }
        };

        Runnable unregister = () -> {
            synchronized (mServiceInfoCleanups) {
                mServiceInfoCleanups.remove(cleanupHolder[0]);
            }
            if (!unregistered.compareAndSet(false, true)) {
                return;
            }
            try {
                mNsdManager.unregisterServiceInfoCallback(callback);
            } catch (IllegalArgumentException ignored) {
                // Already unregistered
            }
        };
        cleanupHolder[0] = unregister;
        synchronized (mServiceInfoCleanups) {
            mServiceInfoCleanups.add(unregister);
        }
        mNsdManager.registerServiceInfoCallback(service, Runnable::run, callback);
    }

    @SuppressWarnings("deprecation")
    private void resolveServiceLegacy(NsdServiceInfo service) {
        mNsdManager.resolveService(service, new ResolveListener());
    }

    private void unregisterAllServiceInfoCallbacks() {
        List<Runnable> cleanups;
        synchronized (mServiceInfoCleanups) {
            cleanups = new ArrayList<>(mServiceInfoCleanups);
            mServiceInfoCleanups.clear();
        }
        for (Runnable cleanup : cleanups) {
            cleanup.run();
        }
    }

    public void connectToServer(String hostname, int port)
    {
        // Must run on a separate thread, running network operation on the main
        // thread leads to NetworkOnMainThreadException exceptions
        Thread connectThread = new Thread(() -> {
            try {
                InetAddress address = InetAddress.getByName(hostname);
                connectToServer(address, port);
            } catch (UnknownHostException e) {
                e.printStackTrace();
            }
        });
        connectThread.setDaemon(true);
        connectThread.start();
    }

    private synchronized void connectToServer(InetAddress address, int port)
    {
        if (port >= 65536) {
            return;
        }
        // Execute a ping command to wake up the local wifi interface, not sure why this is needed
        // but it works
        Utility.executeShellCommand( "ping", "-c", "-1", address.getHostAddress() );

        NetplayRoomServerHandler roomClient = new NetplayRoomServerHandler(mDeviceName, address, port,
                new NetplayRoomServerHandler.OnServerRoomData() {
                    @Override
                    public void onServerRoomData(int netplayVersion, String serverName, String romMd5) {
                        mOnServerData.onValidServerFound(netplayVersion, mClients.size() - 1, serverName, romMd5);
                    }

                    @Override
                    public void onServerRegistration(int regId, int player, String videoPlugin, String rspPlugin,
                                                     InetAddress address, int port) {
                        mOnServerData.onServerRegistration(regId, player, videoPlugin, rspPlugin, address, port);
                    }

                    @Override
                    public void onServerStartGame() {
                        mOnServerData.onServerStart();
                        stopListening();
                    }
                });

        if (!mClients.contains(roomClient)) {
            roomClient.connectAsync();
            mClients.add(roomClient);
        }
    }

    /**
     * Constructor
     */
    public NetplayRoomClient(Context context, String deviceName, OnServerFound onServerData)
    {
        // Context for creating NSD service
        mDeviceName = deviceName;
        mOnServerData = onServerData;

        WifiManager wifi = (WifiManager) context.getApplicationContext().getSystemService(Context.WIFI_SERVICE);
        mMulticastLock = wifi.createMulticastLock("multicastLock");
        mMulticastLock.setReferenceCounted(true);
        mMulticastLock.acquire();

        initializeDiscoveryListener();

        mNsdManager = (NsdManager) context.getSystemService(Context.NSD_SERVICE);
        mNsdManager.discoverServices(NetplayRoomServer.DEFAULT_SERVICE_TYPE, NsdManager.PROTOCOL_DNS_SD, mDiscoveryListener);
    }

    private void initializeDiscoveryListener()
    {
        mDiscoveryListener = new NsdManager.DiscoveryListener() {

            // Called as soon as service discovery begins.
            @Override
            public void onDiscoveryStarted(String regType) {
                Log.i(TAG, "NSD Service discovery started");
            }

            @Override
            public void onServiceFound(NsdServiceInfo service) {
                Log.i(TAG, "NSD Service discovery success: " + service);
                if (!service.getServiceType().equals(NetplayRoomServer.DEFAULT_SERVICE_TYPE)) {
                    Log.i(TAG, "NSD Unknown Service Type: " + service.getServiceType());
                } else if (service.getServiceName().contains(NetplayRoomServer.DEFAULT_SERVICE_NAME)){
                    Log.i(TAG, "NSD Found service: " + service.getServiceName());
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
                        resolveServiceApi34(service);
                    } else {
                        resolveServiceLegacy(service);
                    }
                }
            }

            @Override
            public void onServiceLost(NsdServiceInfo service) {
                // When the network service is no longer available.
                // Internal bookkeeping code goes here.
                Log.e(TAG, "NSD service lost: " + service);
            }

            @Override
            public void onDiscoveryStopped(String serviceType) {
                Log.i(TAG, "NSD Discovery stopped: " + serviceType);
            }

            @Override
            public void onStartDiscoveryFailed(String serviceType, int errorCode) {
                Log.e(TAG, "NSD Discovery failed: Error code:" + errorCode);

                try {
                    mNsdManager.stopServiceDiscovery(this);
                } catch (IllegalArgumentException e) {
                    e.printStackTrace();
                }
            }

            @Override
            public void onStopDiscoveryFailed(String serviceType, int errorCode) {
                Log.e(TAG, "NSD Discovery failed: Error code:" + errorCode);
                mNsdManager.stopServiceDiscovery(this);
            }
        };
    }

    public void registerServer(int serverId)
    {
        mClients.get(serverId).registerToRoomAsync();
    }

    public void stopListening()
    {
        unregisterAllServiceInfoCallbacks();
        mMulticastLock.release();
    }

    public void leaveServer() {
        unregisterAllServiceInfoCallbacks();
        for (NetplayRoomServerHandler serverHandler : mClients) {
            serverHandler.leaveRoomAsync();
        }

        mMulticastLock.release();
    }
}
