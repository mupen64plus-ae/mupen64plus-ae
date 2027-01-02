package paulscode.android.mupen64plusae.netplay.room;

import android.content.Context;
import android.net.nsd.NsdManager;
import android.net.nsd.NsdServiceInfo;
import android.net.wifi.WifiManager;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;

import java.io.IOException;
import java.net.ServerSocket;
import java.net.Socket;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.Random;
import java.util.Set;

import paulscode.android.mupen64plusae.persistent.AppData;
import paulscode.android.mupen64plusae.persistent.GlobalPrefs;
import paulscode.android.mupen64plusae.util.DeviceUtil;

import static android.content.Context.WIFI_SERVICE;

public class NetplayRoomServer {

    public interface OnClientFound {

        /**
         * Called when a player registers
         * @param playerNumber Player number
         * @param deviceName Device name
         * @param regId Registration ID assigned to this client
         */
        void onClientRegistration(int playerNumber, String deviceName, int regId);

        /**
         * Called when a player leaves
         * @param playerNumber Player number
         * @param regId Registration ID assigned to this client
         */
        void onClienLeave(int playerNumber, int regId);

        /**
         * Called when we a get a room code
         * @param roomCode Room code
         */
        void onRoomCode(long roomCode);
    }

    static final String TAG = "NetplayRoomServer";

    static final String DEFAULT_SERVICE_NAME = "M64PlusAE";
    static final String DEFAULT_SERVICE_TYPE = "_m64plusae._tcp.";

    // Port where the netplay server is listening
    private int mServerPort;

    // TCP server used to communicate game data
    private ServerSocket mServerSocket = null;

    // Broadcast service through NSD
    private NsdManager mNsdManager;

    // NSD registration listener
    private NsdManager.RegistrationListener mRegistrationListener;

    private final WifiManager.MulticastLock mMulticastLock;

    // Service name used for NSD
    private String mNsdServiceName;

    // True if we are running
    private volatile boolean mRunning = true;

    // True while an NSD service registration is active
    private boolean mNsdRegistered = false;

    // Device name
    private final String mDeviceName;

    // ROM MD5
    private final String mRomMd5;

    // Video plugin
    private final String mVideoPlugin;

    // RSP plugin
    private final String mRspPlugin;

    // Context for creating NSD service
    private final Context mContext;

    // Called when a client is found
    private final OnClientFound mOnClientFound;

    private Object mOnClientFoundMutex = new Object();

    // List of clients
    private final ArrayList<NetplayRoomClientHandler> mClients = new ArrayList<>();

    // List of registration ids
    private final Set<Integer> mRegistrationIds = new HashSet<>();

    // Handler for registering for the NSD service repeatedly
    private final Handler mHandler = new Handler(Looper.getMainLooper());

    private final Object mClientSyncObject = new Object();

    /**
     * Constructor
     * @param serverPort Port in which the netplay server is listening on
     */
    public NetplayRoomServer(Context context, String deviceName, String romMd5, String videoPlugin, String rspPlugin,
                             int serverPort, OnClientFound onClientFound)
    {
        mContext = context;
        mDeviceName = deviceName;
        mRomMd5 = romMd5;
        mVideoPlugin = videoPlugin;
        mRspPlugin = rspPlugin;
        mServerPort = serverPort;
        mOnClientFound = onClientFound;
        mNsdServiceName = DEFAULT_SERVICE_NAME;

        NetplayRoomClientHandler.resetPlayers();

        WifiManager wifi = (WifiManager) mContext.getApplicationContext().getSystemService(WIFI_SERVICE);
        mMulticastLock = wifi != null ? wifi.createMulticastLock("multicastLock") : null;
        if (mMulticastLock != null) {
            mMulticastLock.setReferenceCounted(true);
            try {
                mMulticastLock.acquire();
            } catch (SecurityException e) {
                Log.w(TAG, "Unable to acquire multicast lock: " + e.getMessage());
            }
        }

        AppData appData = new AppData(context);
        GlobalPrefs globalPrefs = new GlobalPrefs(context, appData);

        try {
            int port = globalPrefs.useUpnpToMapNetplayPorts ? 0 : globalPrefs.netplayRoomTcpPort;
            try {
                mServerSocket = new ServerSocket(port);
            } catch (IOException e) {
                Log.w(TAG, "Failed to bind room TCP port " + port + ", falling back to ephemeral port", e);
                if (port != 0) {
                    mServerSocket = new ServerSocket(0);
                } else {
                    throw e;
                }
            }

            // Thread used to listen for new connections
            Thread serverThread = new Thread(this::runTcpServer);
            serverThread.start();
        } catch (IOException e) {
            e.printStackTrace();
        }

        // Register NSD service once (avoiding 2s unregister/re-register churn)
        mHandler.postDelayed(this::registerService, 250);
    }

    public int getServerPort()
    {
        return mServerSocket != null ? mServerSocket.getLocalPort() : 0;
    }

    public void registerService() {
        if (!mRunning || mServerSocket == null || mNsdRegistered) {
            return;
        }
        if (!DeviceUtil.hasLocalNetworkPermission(mContext)) {
            Log.w(TAG, "Skipping NSD registration: ACCESS_LOCAL_NETWORK permission not granted");
            return;
        }

        mRegistrationListener = new NsdManager.RegistrationListener() {

            @Override
            public void onServiceRegistered(NsdServiceInfo nsdServiceInfo) {
                Log.i(TAG, "NSD Service has been registered: " + nsdServiceInfo.getServiceName());
                // Save the service name. Android may have changed it in order to
                // resolve a conflict, so update the name you initially requested
                // with the name Android actually used.
                mNsdServiceName = nsdServiceInfo.getServiceName();
            }

            @Override
            public void onRegistrationFailed(NsdServiceInfo serviceInfo, int errorCode) {
                Log.e(TAG, "NSD registration failure, code=" + errorCode);
                mNsdRegistered = false;
                if (mRunning) {
                    mHandler.postDelayed(NetplayRoomServer.this::registerService, 2000);
                }
            }

            @Override
            public void onServiceUnregistered(NsdServiceInfo arg0) {
                Log.i(TAG, "NSD Service has been unregistered");
                mNsdRegistered = false;
            }

            @Override
            public void onUnregistrationFailed(NsdServiceInfo serviceInfo, int errorCode) {
                Log.e(TAG, "NSD unregistration failure, code=" + errorCode);
            }
        };

        // Do not hardcode setHost/setHostAddresses: letting NsdManager advertise
        // the device's active interface addresses ensures both IPv4 and IPv6 work on LAN.
        NsdServiceInfo serviceInfo = new NsdServiceInfo();
        serviceInfo.setServiceName(mNsdServiceName);
        serviceInfo.setServiceType(DEFAULT_SERVICE_TYPE);
        serviceInfo.setPort(mServerSocket.getLocalPort());
        serviceInfo.setAttribute("dummy", "dummy");

        Log.i(TAG, "NSD registering: " + serviceInfo);

        mNsdManager = (NsdManager) mContext.getSystemService(Context.NSD_SERVICE);
        if (mNsdManager != null) {
            try {
                mNsdRegistered = true;
                mNsdManager.registerService(serviceInfo, NsdManager.PROTOCOL_DNS_SD, mRegistrationListener);
            } catch (SecurityException e) {
                mNsdRegistered = false;
                Log.w(TAG, "NSD registration denied by local network permission: " + e.getMessage());
            }
        }
    }

    private void unregisterServiceSafely()
    {
        if (mNsdManager != null && mRegistrationListener != null && mNsdRegistered) {
            mNsdRegistered = false;
            try {
                mNsdManager.unregisterService(mRegistrationListener);
            } catch (IllegalArgumentException ignored) {
            }
        }
    }

    private int allocateRegId(Random rand)
    {
        synchronized (mRegistrationIds) {
            int regId = rand.nextInt();
            while (regId == 0 || mRegistrationIds.contains(regId)) {
                regId = rand.nextInt();
            }
            mRegistrationIds.add(regId);
            return regId;
        }
    }

    private void runTcpServer() {

        Log.i(TAG, "Started Room TCP server");
        Random rand = new Random();

        while (mRunning) {
            try {
                // Get a valid non-zero registration ID that doesn't exist yet
                int regId = allocateRegId(rand);

                Socket socketAccepted = mServerSocket.accept();

                synchronized (mClientSyncObject) {
                    mClients.add(new NetplayRoomClientHandler(mDeviceName, mRomMd5, mVideoPlugin, mRspPlugin,
                            regId, mServerPort, socketAccepted,
                            new NetplayRoomClientHandler.OnClientRegistered() {
                                @Override
                                public void onClientRegistration(int playerNumber, String deviceName, int clientRegId) {
                                    synchronized (mOnClientFoundMutex) {
                                        mOnClientFound.onClientRegistration(playerNumber, deviceName, clientRegId);
                                    }
                                }

                                @Override
                                public void onClientLeave(int playerNumber, int clientRegId) {
                                    synchronized (mOnClientFoundMutex) {
                                        mOnClientFound.onClienLeave(playerNumber, clientRegId);
                                    }
                                }

                                @Override
                                public void onRoomCode(long roomCode) {
                                    synchronized (mOnClientFoundMutex) {
                                        mOnClientFound.onRoomCode(roomCode);
                                    }
                                }
                            }));
                }
            } catch (IOException e) {
                if (mRunning) {
                    e.printStackTrace();
                }
                mRunning = false;
            }
        }
    }

    public int registerPlayerOne()
    {
        return allocateRegId(new Random());
    }

    public void start()
    {
        ArrayList<NetplayRoomClientHandler> clientsSnapshot;
        synchronized (mClientSyncObject) {
            clientsSnapshot = new ArrayList<>(mClients);
        }
        for (NetplayRoomClientHandler client : clientsSnapshot) {
            client.sendStartAsync();
        }

        stopServer(false);
    }

    public void stopServer()
    {
        stopServer(true);
    }

    public void stopServer(boolean closeClients)
    {
        mRunning = false;
        mHandler.removeCallbacksAndMessages(null);
        mHandler.post(this::unregisterServiceSafely);

        try {
            if (mServerSocket != null) {
                mServerSocket.close();
            }
        } catch (IOException e) {
            e.printStackTrace();
        }

        if (closeClients) {
            ArrayList<NetplayRoomClientHandler> clientsSnapshot;
            synchronized (mClientSyncObject) {
                clientsSnapshot = new ArrayList<>(mClients);
                mClients.clear();
            }
            for (NetplayRoomClientHandler client : clientsSnapshot) {
                client.close();
            }
        }

        if (mMulticastLock != null && mMulticastLock.isHeld()) {
            mMulticastLock.release();
        }
    }

    public void updateServerPort(int serverPort)
    {
        mServerPort = serverPort;

        synchronized (mClientSyncObject) {
            for (NetplayRoomClientHandler client : mClients) {
                client.updateServerPort(serverPort);
            }
        }
    }
}
