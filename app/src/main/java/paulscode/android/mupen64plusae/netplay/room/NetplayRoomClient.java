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
import java.util.HashMap;
import java.util.LinkedList;
import java.util.List;
import java.util.Queue;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;

import paulscode.android.mupen64plusae.util.DeviceUtil;

public class NetplayRoomClient {

    static final String TAG = "NetplayRoomClient";

    public interface OnServerFound
    {
        /**
         * Called when a valid server is found
         * @param netplayVersion Server netplay version
         * @param serverId Server ID
         * @param serverName Server name
         * @param romMd5 Rom MD5
         */
        void onValidServerFound(int netplayVersion, int serverId, String serverName, String romMd5);

        /**
         * Called when a previously found server disconnects or disappears
         * @param serverId Server ID
         */
        void onServerRemoved(int serverId);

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

    // Stable server ID allocator & active room handlers
    private final AtomicInteger mNextServerId = new AtomicInteger(1);
    private final HashMap<Integer, NetplayRoomServerHandler> mClientsById = new HashMap<>();
    private final HashMap<String, Integer> mNsdServiceToServerId = new HashMap<>();

    // Pending API 34+ service info callback cleanups (keyed by NSD service name)
    private final HashMap<String, Runnable> mServiceInfoCleanups = new HashMap<>();

    // Serialized queue for legacy (API < 34) NsdManager.resolveService() calls
    private final Queue<NsdServiceInfo> mPendingLegacyResolves = new LinkedList<>();
    private boolean mLegacyResolveInProgress = false;

    private final AtomicBoolean mDiscoveryActive = new AtomicBoolean(false);

    private final OnServerFound mOnServerData;

    private static String normalizeServiceType(String serviceType) {
        if (serviceType == null) {
            return "";
        }
        return serviceType.endsWith(".") ? serviceType.substring(0, serviceType.length() - 1) : serviceType;
    }

    /**
     * Rank addresses for LAN/WAN peer connection:
     * 3 = IPv4, 2 = global unicast IPv6, 1 = other non-loopback IPv6 (e.g. link-local), 0 = none
     */
    private static int addressPriority(InetAddress address) {
        if (address == null || address.isLoopbackAddress() || address.isMulticastAddress()) {
            return 0;
        }
        if (address instanceof Inet4Address) {
            return 3;
        }
        if (DeviceUtil.isGlobalUnicastIpv6(address)) {
            return 2;
        }
        return 1;
    }

    private static InetAddress selectBestAddress(List<InetAddress> addresses) {
        InetAddress best = null;
        int bestRank = 0;
        for (InetAddress candidate : addresses) {
            int rank = addressPriority(candidate);
            if (rank > bestRank) {
                bestRank = rank;
                best = candidate;
            }
        }
        return best;
    }

    @SuppressWarnings("deprecation")
    private void pumpLegacyResolveQueue() {
        NsdServiceInfo next;
        synchronized (mPendingLegacyResolves) {
            if (mLegacyResolveInProgress || mPendingLegacyResolves.isEmpty() || !mDiscoveryActive.get()) {
                return;
            }
            next = mPendingLegacyResolves.poll();
            mLegacyResolveInProgress = true;
        }

        if (next == null || mNsdManager == null) {
            synchronized (mPendingLegacyResolves) {
                mLegacyResolveInProgress = false;
            }
            return;
        }

        try {
            mNsdManager.resolveService(next, new NsdManager.ResolveListener() {
                @Override
                public void onResolveFailed(NsdServiceInfo serviceInfo, int errorCode) {
                    Log.e(TAG, "Resolve failed: " + errorCode);
                    finishLegacyResolve();
                }

                @Override
                public void onServiceResolved(NsdServiceInfo serviceInfo) {
                    InetAddress host = serviceInfo.getHost();
                    if (host == null) {
                        Log.e(TAG, "Resolve Succeeded but host is null");
                    } else {
                        Log.i(TAG, "Resolve Succeeded. host=" + host.getHostAddress() +
                                " port=" + serviceInfo.getPort());
                        connectToServer(host, serviceInfo.getPort(), serviceInfo.getServiceName());
                    }
                    finishLegacyResolve();
                }

                private void finishLegacyResolve() {
                    synchronized (mPendingLegacyResolves) {
                        mLegacyResolveInProgress = false;
                    }
                    pumpLegacyResolveQueue();
                }
            });
        } catch (SecurityException e) {
            Log.w(TAG, "NSD resolveService denied by local network permission: " + e.getMessage());
            synchronized (mPendingLegacyResolves) {
                mLegacyResolveInProgress = false;
            }
        }
    }

    @RequiresApi(Build.VERSION_CODES.UPSIDE_DOWN_CAKE)
    private void resolveServiceApi34(NsdServiceInfo service) {
        final String serviceName = service.getServiceName();
        final Runnable[] cleanupHolder = new Runnable[1];
        final AtomicBoolean unregistered = new AtomicBoolean(false);
        NsdManager.ServiceInfoCallback callback = new NsdManager.ServiceInfoCallback() {
            private InetAddress mConnectedHost = null;
            private int mConnectedPort = -1;

            @Override
            public void onServiceInfoCallbackRegistrationFailed(int errorCode) {
                Log.e(TAG, "Resolve callback registration failed: " + errorCode);
                // NsdManager already removes the listener before invoking this callback.
                unregistered.set(true);
                removeCleanupEntry();
            }

            @Override
            public void onServiceUpdated(@NonNull NsdServiceInfo serviceInfo) {
                List<InetAddress> addresses = serviceInfo.getHostAddresses();
                int port = serviceInfo.getPort();
                if (addresses.isEmpty() || port <= 0) {
                    return;
                }
                InetAddress bestHost = selectBestAddress(addresses);
                if (bestHost == null) {
                    return;
                }

                // Connect on first usable address, or upgrade if a better address family
                // (e.g. IPv4 or global IPv6 instead of link-local IPv6) or new port arrives.
                boolean isBetter = mConnectedHost == null
                        || mConnectedPort != port
                        || addressPriority(bestHost) > addressPriority(mConnectedHost);

                if (isBetter) {
                    mConnectedHost = bestHost;
                    mConnectedPort = port;
                    Log.i(TAG, "Resolve Succeeded. host=" + bestHost.getHostAddress() + " port=" + port);
                    connectToServer(bestHost, port, serviceInfo.getServiceName());

                    // Stop listening for updates once we have an IPv4 address
                    if (bestHost instanceof Inet4Address) {
                        cleanup();
                    }
                }
            }

            @Override
            public void onServiceLost() {
                removeServerByServiceName(serviceName);
                cleanup();
            }

            @Override
            public void onServiceInfoCallbackUnregistered() {
                unregistered.set(true);
                removeCleanupEntry();
            }

            private void removeCleanupEntry() {
                synchronized (mServiceInfoCleanups) {
                    if (mServiceInfoCleanups.get(serviceName) == cleanupHolder[0]) {
                        mServiceInfoCleanups.remove(serviceName);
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
                if (mServiceInfoCleanups.get(serviceName) == cleanupHolder[0]) {
                    mServiceInfoCleanups.remove(serviceName);
                }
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
        Runnable previous;
        synchronized (mServiceInfoCleanups) {
            previous = mServiceInfoCleanups.put(serviceName, unregister);
        }
        if (previous != null) {
            previous.run();
        }
        try {
            mNsdManager.registerServiceInfoCallback(service, Runnable::run, callback);
        } catch (SecurityException e) {
            Log.w(TAG, "NSD registerServiceInfoCallback denied by local network permission: " + e.getMessage());
            unregister.run();
        }
    }

    private void resolveServiceLegacy(NsdServiceInfo service) {
        synchronized (mPendingLegacyResolves) {
            mPendingLegacyResolves.add(service);
        }
        pumpLegacyResolveQueue();
    }

    private void unregisterAllServiceInfoCallbacks() {
        List<Runnable> cleanups;
        synchronized (mServiceInfoCleanups) {
            cleanups = new ArrayList<>(mServiceInfoCleanups.values());
            mServiceInfoCleanups.clear();
        }
        for (Runnable cleanup : cleanups) {
            cleanup.run();
        }
        synchronized (mPendingLegacyResolves) {
            mPendingLegacyResolves.clear();
        }
    }

    public void connectToServer(String hostname, int port)
    {
        if (hostname == null || port <= 0 || port >= 65536) {
            return;
        }
        String trimmed = hostname.trim();
        // Allow bracketed IPv6 literals like [2001:db8::1]
        if (trimmed.startsWith("[") && trimmed.endsWith("]") && trimmed.length() > 2) {
            trimmed = trimmed.substring(1, trimmed.length() - 1);
        }
        final String resolvedHost = trimmed;
        if (resolvedHost.isEmpty()) {
            return;
        }

        // Must run on a separate thread, running network operation on the main
        // thread leads to NetworkOnMainThreadException exceptions
        Thread connectThread = new Thread(() -> {
            try {
                List<InetAddress> addresses = OnlineNetplayHandler.resolveOrdered(resolvedHost, false);
                for (InetAddress address : addresses) {
                    connectToServer(address, port);
                }
            } catch (UnknownHostException e) {
                e.printStackTrace();
            }
        });
        connectThread.setDaemon(true);
        connectThread.start();
    }

    public void connectToServer(InetAddress address, int port)
    {
        connectToServer(address, port, null, -1);
    }

    public void connectToRelayedServer(InetAddress address, int localRoomPort, int localGamePort)
    {
        connectToServer(address, localRoomPort, null, localGamePort);
    }

    private void connectToServer(InetAddress address, int port, String nsdServiceName)
    {
        connectToServer(address, port, nsdServiceName, -1);
    }

    private synchronized void connectToServer(InetAddress address, int port, String nsdServiceName,
                                              final int relayGamePortOverride)
    {
        if (address == null || port <= 0 || port >= 65536) {
            return;
        }

        // Skip if we already have an active handler for this exact endpoint
        for (NetplayRoomServerHandler existing : mClientsById.values()) {
            if (existing.getAddress().equals(address) && existing.getPort() == port) {
                return;
            }
        }

        // If this NSD service name was previously connected at a different address/port, clean up old entry
        if (nsdServiceName != null) {
            Integer prevId = mNsdServiceToServerId.get(nsdServiceName);
            if (prevId != null) {
                NetplayRoomServerHandler prevHandler = mClientsById.remove(prevId);
                if (prevHandler != null) {
                    prevHandler.disconnect();
                    mOnServerData.onServerRemoved(prevId);
                }
            }
        }

        final int serverId = mNextServerId.getAndIncrement();
        final NetplayRoomServerHandler[] handlerHolder = new NetplayRoomServerHandler[1];
        NetplayRoomServerHandler roomClient = new NetplayRoomServerHandler(mDeviceName, address, port,
                new NetplayRoomServerHandler.OnServerRoomData() {
                    @Override
                    public void onServerRoomData(int netplayVersion, String serverName, String romMd5) {
                        boolean stillTracked;
                        synchronized (NetplayRoomClient.this) {
                            stillTracked = mClientsById.get(serverId) == handlerHolder[0];
                        }
                        if (stillTracked) {
                            mOnServerData.onValidServerFound(netplayVersion, serverId, serverName, romMd5);
                        }
                    }

                    @Override
                    public void onServerRegistration(int regId, int player, String videoPlugin, String rspPlugin,
                                                     InetAddress address, int port) {
                        if (relayGamePortOverride > 0) {
                            mOnServerData.onServerRegistration(regId, player, videoPlugin, rspPlugin,
                                    RelayProtocol.loopbackIpv4(), relayGamePortOverride);
                        } else {
                            mOnServerData.onServerRegistration(regId, player, videoPlugin, rspPlugin, address, port);
                        }
                    }

                    @Override
                    public void onServerStartGame() {
                        mOnServerData.onServerStart();
                        stopListening();
                    }

                    @Override
                    public void onServerDisconnected() {
                        boolean removed = false;
                        synchronized (NetplayRoomClient.this) {
                            if (mClientsById.get(serverId) == handlerHolder[0]) {
                                mClientsById.remove(serverId);
                                removed = true;
                            }
                            if (nsdServiceName != null && Integer.valueOf(serverId).equals(mNsdServiceToServerId.get(nsdServiceName))) {
                                mNsdServiceToServerId.remove(nsdServiceName);
                            }
                        }
                        if (removed) {
                            mOnServerData.onServerRemoved(serverId);
                        }
                    }
                });
        handlerHolder[0] = roomClient;

        mClientsById.put(serverId, roomClient);
        if (nsdServiceName != null) {
            mNsdServiceToServerId.put(nsdServiceName, serverId);
        }
        roomClient.connectAsync();
    }

    private void removeServerByServiceName(String serviceName)
    {
        if (serviceName == null) {
            return;
        }
        Integer serverId;
        NetplayRoomServerHandler handler = null;
        synchronized (this) {
            serverId = mNsdServiceToServerId.remove(serviceName);
            if (serverId != null) {
                handler = mClientsById.remove(serverId);
            }
        }
        if (handler != null) {
            handler.disconnect();
            mOnServerData.onServerRemoved(serverId);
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
        mMulticastLock = wifi != null ? wifi.createMulticastLock("multicastLock") : null;
        if (mMulticastLock != null) {
            mMulticastLock.setReferenceCounted(true);
            try {
                mMulticastLock.acquire();
            } catch (SecurityException e) {
                Log.w(TAG, "Unable to acquire multicast lock: " + e.getMessage());
            }
        }

        initializeDiscoveryListener();

        mNsdManager = (NsdManager) context.getSystemService(Context.NSD_SERVICE);
        if (mNsdManager != null) {
            if (!DeviceUtil.hasLocalNetworkPermission(context)) {
                Log.w(TAG, "Skipping NSD discovery: ACCESS_LOCAL_NETWORK permission not granted");
            } else {
                try {
                    mDiscoveryActive.set(true);
                    mNsdManager.discoverServices(NetplayRoomServer.DEFAULT_SERVICE_TYPE, NsdManager.PROTOCOL_DNS_SD, mDiscoveryListener);
                } catch (SecurityException e) {
                    mDiscoveryActive.set(false);
                    Log.w(TAG, "NSD discovery denied by local network permission: " + e.getMessage());
                }
            }
        }
    }

    private void initializeDiscoveryListener()
    {
        final String expectedServiceType = normalizeServiceType(NetplayRoomServer.DEFAULT_SERVICE_TYPE);

        mDiscoveryListener = new NsdManager.DiscoveryListener() {

            // Called as soon as service discovery begins.
            @Override
            public void onDiscoveryStarted(String regType) {
                Log.i(TAG, "NSD Service discovery started");
            }

            @Override
            public void onServiceFound(NsdServiceInfo service) {
                Log.i(TAG, "NSD Service discovery success: " + service);
                if (!normalizeServiceType(service.getServiceType()).equals(expectedServiceType)) {
                    Log.i(TAG, "NSD Unknown Service Type: " + service.getServiceType());
                } else if (service.getServiceName() != null
                        && service.getServiceName().contains(NetplayRoomServer.DEFAULT_SERVICE_NAME)) {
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
                Log.i(TAG, "NSD service lost: " + service);
                if (service != null) {
                    removeServerByServiceName(service.getServiceName());
                }
            }

            @Override
            public void onDiscoveryStopped(String serviceType) {
                Log.i(TAG, "NSD Discovery stopped: " + serviceType);
            }

            @Override
            public void onStartDiscoveryFailed(String serviceType, int errorCode) {
                Log.e(TAG, "NSD Discovery failed: Error code:" + errorCode);
                stopDiscoverySafely();
            }

            @Override
            public void onStopDiscoveryFailed(String serviceType, int errorCode) {
                Log.e(TAG, "NSD Discovery failed: Error code:" + errorCode);
                stopDiscoverySafely();
            }
        };
    }

    private void stopDiscoverySafely()
    {
        if (mDiscoveryActive.compareAndSet(true, false) && mNsdManager != null && mDiscoveryListener != null) {
            try {
                mNsdManager.stopServiceDiscovery(mDiscoveryListener);
            } catch (IllegalArgumentException ignored) {
            }
        }
    }

    private void releaseMulticastLockSafely()
    {
        if (mMulticastLock != null && mMulticastLock.isHeld()) {
            mMulticastLock.release();
        }
    }

    public synchronized void registerServer(int serverId)
    {
        NetplayRoomServerHandler handler = mClientsById.get(serverId);
        if (handler != null) {
            handler.registerToRoomAsync();
        }
    }

    public void leaveRegisteredServer(int serverId)
    {
        NetplayRoomServerHandler handler;
        synchronized (this) {
            handler = mClientsById.remove(serverId);
            if (handler != null) {
                mNsdServiceToServerId.values().remove(serverId);
            }
        }
        if (handler != null) {
            handler.leaveRoomAsync();
            mOnServerData.onServerRemoved(serverId);
        }
    }

    public void stopListening()
    {
        stopDiscoverySafely();
        unregisterAllServiceInfoCallbacks();
        releaseMulticastLockSafely();
    }

    public void leaveServer() {
        stopDiscoverySafely();
        unregisterAllServiceInfoCallbacks();
        ArrayList<NetplayRoomServerHandler> clientsSnapshot;
        synchronized (this) {
            clientsSnapshot = new ArrayList<>(mClientsById.values());
            mClientsById.clear();
            mNsdServiceToServerId.clear();
        }
        for (NetplayRoomServerHandler serverHandler : clientsSnapshot) {
            serverHandler.leaveRoomAsync();
        }

        releaseMulticastLockSafely();
    }
}
