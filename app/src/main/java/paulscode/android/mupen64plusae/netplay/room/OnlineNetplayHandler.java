package paulscode.android.mupen64plusae.netplay.room;

import android.util.Log;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.Inet4Address;
import java.net.Inet6Address;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.net.UnknownHostException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

public class OnlineNetplayHandler {


    static final int INIT_SESSION = 0;
    static final int REGISTER_NP_SERVER = 1;
    static final int NP_SERVER_GAME_STARTED = 2;
    static final int NP_CLIENT_REQUEST_REGISTRATION = 3;
    static final int NP_CLIENT_REQUEST_REGISTRATION_V2 = 5;
    static final int INIT_SESSION_RESPONSE = 100;
    static final int NP_CLIENT_REQUEST_REGISTRATION_RESPONSE = 103;
    static final int NP_CLIENT_REQUEST_REGISTRATION_V2_RESPONSE = 105;

    static final int INIT_SESSION_RESPONSE_SIZE = 4;
    static final int NP_CLIENT_REQUEST_REGISTRATION_RESPONSE_SIZE = 50;
    static final int NP_CLIENT_REQUEST_REGISTRATION_V2_RESPONSE_SIZE = 62;

    static final int ONLINE_NETPLAY_VERSION = 2;
    private static final int CONNECT_TIMEOUT_MS = 5000;

    static InetAddress resolveIpv4OrFirst(String host) throws UnknownHostException
    {
        InetAddress[] addresses = InetAddress.getAllByName(host);
        for (InetAddress candidate : addresses) {
            if (candidate instanceof Inet4Address) {
                return candidate;
            }
        }
        return addresses[0];
    }

    /**
     * Resolve all addresses for a host, ordered with preferred address family first
     * so callers can seamlessly support IPv4-only, IPv6-only, and dual-stack networks.
     */
    static List<InetAddress> resolveOrdered(String host, boolean preferIpv6) throws UnknownHostException
    {
        InetAddress[] all = InetAddress.getAllByName(host);
        List<InetAddress> preferred = new ArrayList<>();
        List<InetAddress> secondary = new ArrayList<>();
        for (InetAddress addr : all) {
            if (preferIpv6 ? (addr instanceof Inet6Address) : (addr instanceof Inet4Address)) {
                preferred.add(addr);
            } else {
                secondary.add(addr);
            }
        }
        preferred.addAll(secondary);
        return preferred;
    }

    interface OnOnlineNetplayData {
        /**
         * Called when init response is provided by the server
         * @param success True if initialization was successful
         */
        void onInitSessionResponse(boolean success);

        /**
         * Called when the server responds to a registration data request
         * @param address Address of server
         * @param port Port of server or -1 if server was not found
         */
        void onRoomData(InetAddress address, int port);

        /**
         * Called when the room is hosted via np-room-manager relay + UDP hole punching.
         * Ownership of the open control socket has been transferred to relayBridge.
         */
        default void onRelayRoomJoined(RelayClientBridge relayBridge) {
            if (relayBridge != null) {
                relayBridge.stop();
            }
        }
    }

    static final String TAG = "OnlineNetplayHandler";

    // Callback for when online netplay data arrives
    private final OnOnlineNetplayData mOnOnlineNetplayData;

    // Online netplay server addresses to try in order
    private final List<InetAddress> mOnlineNetplayServerAddresses;

    // Online netplay server port
    int mOnlineNetplayServerPort;

    // Local room server port used for netplay
    int mLocalServerRoomPort;

    // Client socket
    private Socket mClientSocket;
    private InetAddress mConnectedAddress;
    private volatile boolean mTransferredSocketToRelay = false;

    // Output socket stream
    private OutputStream mSocketOutputStream;

    // Output socket synchronization object
    private final Object mSocketOutputSync = new Object();

    // Input socket stream
    private InputStream mSocketInputStream;

    // Send and receive buffers
    private final ByteBuffer mSendBuffer = ByteBuffer.allocate(100);
    private final ByteBuffer mReceiveBuffer = ByteBuffer.allocate(300);

    // True if we are running
    volatile boolean mRunning = false;

    // Synchronizes waiting for INIT_SESSION_RESPONSE before sending follow-up messages
    private final CountDownLatch mInitLatch = new CountDownLatch(1);
    private volatile boolean mInitSuccess = false;

    // Room ID assigned by the netplay server
    long mRoomId;

    /**
     * Constructor
     * @param address Online netplay server handler address
     * @param port Online netplay server handler port
     * @param localServerRoomPort Local port if we are a server
     * @param roomId Room ID if we are a client
     * @param onOnlineNetplayData Handler of responses
     */
    public OnlineNetplayHandler(InetAddress address, int port, int localServerRoomPort, long roomId,
                                OnOnlineNetplayData onOnlineNetplayData)
    {
        this(java.util.Collections.singletonList(address), port, localServerRoomPort, roomId, onOnlineNetplayData);
    }

    public OnlineNetplayHandler(List<InetAddress> addresses, int port, int localServerRoomPort, long roomId,
                                OnOnlineNetplayData onOnlineNetplayData)
    {
        mOnOnlineNetplayData = onOnlineNetplayData;
        mOnlineNetplayServerAddresses = new ArrayList<>(addresses);
        mOnlineNetplayServerPort = port;
        mLocalServerRoomPort = localServerRoomPort;
        mRoomId = roomId;
    }

    public boolean connectAndGetDataFromCode()
    {
        if (!connect()) {
            mOnOnlineNetplayData.onRoomData(null, -1);
            return false;
        }
        initSession();
        if (awaitInitSession()) {
            requestRegistrationData();
            return true;
        }
        return false;
    }

    public boolean connectAndRequestCode()
    {
        if (!connect()) {
            return false;
        }
        initSession();
        if (awaitInitSession()) {
            registerNetplayServer();
            return true;
        }
        return false;
    }

    private boolean awaitInitSession()
    {
        try {
            if (!mInitLatch.await(10, TimeUnit.SECONDS)) {
                Log.w(TAG, "Timed out waiting for INIT_SESSION_RESPONSE");
                disconnect();
                return false;
            }
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            disconnect();
            return false;
        }
        return mInitSuccess && mRunning;
    }

    private boolean connect()
    {
        mSendBuffer.order(ByteOrder.BIG_ENDIAN);
        mSendBuffer.mark();

        mReceiveBuffer.order(ByteOrder.BIG_ENDIAN);
        mReceiveBuffer.mark();

        for (InetAddress candidate : mOnlineNetplayServerAddresses) {
            if (candidate == null) {
                continue;
            }
            Socket socket = new Socket();
            try {
                socket.connect(new InetSocketAddress(candidate, mOnlineNetplayServerPort), CONNECT_TIMEOUT_MS);
                mClientSocket = socket;
                mConnectedAddress = candidate;
                mSocketOutputStream = mClientSocket.getOutputStream();
                mSocketInputStream = mClientSocket.getInputStream();
                mRunning = true;

                // Thread used to listen for messages
                Thread clientThread = new Thread(this::runTcpClient);
                clientThread.start();
                return true;
            } catch (IOException e) {
                Log.w(TAG, "Failed to connect to " + candidate.getHostAddress() + ":" + mOnlineNetplayServerPort + ": " + e.getMessage());
                try {
                    socket.close();
                } catch (IOException ignored) {
                }
            }
        }
        return false;
    }

    private void initSession()
    {
        if (mSocketOutputStream == null) {
            return;
        }

        synchronized (mSocketOutputSync) {

            try {
                mSendBuffer.reset();
                mSendBuffer.putInt(INIT_SESSION);
                mSendBuffer.putInt(ONLINE_NETPLAY_VERSION);
                mSocketOutputStream.write(mSendBuffer.array(), 0, mSendBuffer.position());
            } catch (IOException e) {
                e.printStackTrace();
            }
        }
    }

    private void registerNetplayServer()
    {
        Log.i(TAG, "Registering netplay server");

        if (mSocketOutputStream == null) {
            return;
        }

        synchronized (mSocketOutputSync) {
            try {
                mSendBuffer.reset();
                mSendBuffer.putInt(REGISTER_NP_SERVER);
                mSendBuffer.putInt(mLocalServerRoomPort);
                mSocketOutputStream.write(mSendBuffer.array(), 0, mSendBuffer.position());
            } catch (IOException e) {
                e.printStackTrace();
            }
        }
    }

    private void requestRegistrationData()
    {
        Log.i(TAG, "Requesting registration data");
        if (mSocketOutputStream == null) {
            return;
        }

        synchronized (mSocketOutputSync) {

            try {
                mSendBuffer.reset();
                mSendBuffer.putInt(NP_CLIENT_REQUEST_REGISTRATION_V2);
                mSendBuffer.putInt(Long.valueOf(mRoomId).intValue());
                mSocketOutputStream.write(mSendBuffer.array(), 0, mSendBuffer.position());
            } catch (IOException e) {
                e.printStackTrace();
            }
        }
    }

    public void notifyGameStartedAsync()
    {
        // Must run on a separate thread, running network operation on the main
        // thread leads to NetworkOnMainThreadException exceptions
        Thread registerThread = new Thread(this::notifyGameStarted);
        registerThread.setDaemon(true);
        registerThread.start();
    }

    private void notifyGameStarted()
    {
        Log.i(TAG, "Notifying game started");

        synchronized (mSocketOutputSync) {

            try {
                mSendBuffer.reset();
                mSendBuffer.putInt(NP_SERVER_GAME_STARTED);

                if (mSocketOutputStream != null && mRunning) {
                    mSocketOutputStream.write(mSendBuffer.array(), 0, mSendBuffer.position());
                }
            } catch (IOException e) {
                if (mRunning) {
                    e.printStackTrace();
                }
            }
        }

        disconnect();
    }

    @SuppressWarnings("SameParameterValue")
    private String getStringFromBuffer(int maxSize)
    {
        byte[] stringBytes = new byte[maxSize];

        mReceiveBuffer.get(stringBytes);
        int stringEndIndex = 0;
        while (stringEndIndex < stringBytes.length && stringBytes[stringEndIndex] != 0) {
            ++stringEndIndex;
        }

        return new String(stringBytes, 0, stringEndIndex, StandardCharsets.ISO_8859_1);
    }

    private void handleInitSessionResponse() throws IOException
    {
        int offset = 0;
        mReceiveBuffer.reset();
        while (offset < INIT_SESSION_RESPONSE_SIZE) {
            int bytesRead = mSocketInputStream.read(mReceiveBuffer.array(), offset,
                    INIT_SESSION_RESPONSE_SIZE - offset);
            if (bytesRead == -1) {
                mRunning = false;
                mInitSuccess = false;
                mInitLatch.countDown();
                return;
            }
            offset += bytesRead;
        }

        boolean success = mReceiveBuffer.getInt() != 0;

        Log.i(TAG, "Init session response, success=" + success);

        mInitSuccess = success;
        mInitLatch.countDown();

        mOnOnlineNetplayData.onInitSessionResponse(success);

        if (!success) {
            disconnect();
        }
    }

    private void handleRequestRegistrationDataResponse() throws IOException
    {
        Log.i(TAG, "handle registration data response");

        int offset = 0;
        mReceiveBuffer.reset();
        while (offset < NP_CLIENT_REQUEST_REGISTRATION_RESPONSE_SIZE) {
            int bytesRead = mSocketInputStream.read(mReceiveBuffer.array(), offset,
                    NP_CLIENT_REQUEST_REGISTRATION_RESPONSE_SIZE - offset);
            if (bytesRead == -1) {
                mRunning = false;
                return;
            }
            offset += bytesRead;
        }

        final int numIpAddressChars = 46;
        String hostname = getStringFromBuffer(numIpAddressChars);
        int port = mReceiveBuffer.getInt();
        Log.i(TAG, "Got room data, ip=" + hostname + " port=" + port);
        InetAddress address = (port != -1 && !hostname.isEmpty()) ? InetAddress.getByName(hostname) : null;
        mOnOnlineNetplayData.onRoomData(address, port);
    }

    private void handleRequestRegistrationDataV2Response() throws IOException
    {
        Log.i(TAG, "handle registration data V2 response");

        int offset = 0;
        mReceiveBuffer.reset();
        while (offset < NP_CLIENT_REQUEST_REGISTRATION_V2_RESPONSE_SIZE) {
            int bytesRead = mSocketInputStream.read(mReceiveBuffer.array(), offset,
                    NP_CLIENT_REQUEST_REGISTRATION_V2_RESPONSE_SIZE - offset);
            if (bytesRead == -1) {
                mRunning = false;
                return;
            }
            offset += bytesRead;
        }

        int mode = mReceiveBuffer.getInt();
        final int numIpAddressChars = 46;
        String hostname = getStringFromBuffer(numIpAddressChars);
        int port = mReceiveBuffer.getInt();
        int peerId = mReceiveBuffer.getInt();
        int peerToken = mReceiveBuffer.getInt();

        Log.i(TAG, "Got room data V2, mode=" + mode + " ip=" + hostname + " port=" + port + " peerId=" + peerId);

        if (mode == RelayProtocol.ROOM_MODE_DIRECT) {
            InetAddress address = (port != -1 && !hostname.isEmpty()) ? InetAddress.getByName(hostname) : null;
            mOnOnlineNetplayData.onRoomData(address, port);
        } else if (mode == RelayProtocol.ROOM_MODE_RELAY && peerId != 0 && peerToken != 0 && mConnectedAddress != null) {
            // Transfer socket ownership cleanly to RelayClientBridge and stop this read loop
            mTransferredSocketToRelay = true;
            mRunning = false;
            RelayClientBridge relayBridge = new RelayClientBridge(
                    mClientSocket, mSocketInputStream, mSocketOutputStream,
                    mConnectedAddress, mOnlineNetplayServerPort,
                    Long.valueOf(mRoomId).intValue(), peerId, peerToken);
            mOnOnlineNetplayData.onRelayRoomJoined(relayBridge);
        } else {
            mOnOnlineNetplayData.onRoomData(null, -1);
        }
    }

    private void runTcpClient()
    {
        Log.i(TAG, "Started online netplay TCP client");

        try {
            while (mRunning)
            {
                // First read the whole message
                try {
                    int offset = 0;
                    mReceiveBuffer.reset();
                    int bytesRead = 0;
                    while (offset < NetplayRoomClientHandler.ID_SIZE && bytesRead != -1) {
                        bytesRead = mSocketInputStream.read(mReceiveBuffer.array(), offset,
                                NetplayRoomClientHandler.ID_SIZE - offset);
                        offset += bytesRead != -1 ? bytesRead : 0;
                    }

                    if (bytesRead == -1 || offset < NetplayRoomClientHandler.ID_SIZE) {
                        mRunning = false;
                    } else {
                        int id = mReceiveBuffer.getInt();

                        Log.i(TAG, "Got message with id=" + id);

                        if (id == INIT_SESSION_RESPONSE) {
                            handleInitSessionResponse();
                        }
                        else if (id == NP_CLIENT_REQUEST_REGISTRATION_RESPONSE) {
                            handleRequestRegistrationDataResponse();
                        }
                        else if (id == NP_CLIENT_REQUEST_REGISTRATION_V2_RESPONSE) {
                            handleRequestRegistrationDataV2Response();
                        }
                        else {
                            mRunning = false;
                        }
                    }
                } catch (IOException e) {
                    if (mRunning) {
                        e.printStackTrace();
                    }
                    mRunning = false;
                    break;
                }
            }
        } finally {
            mInitLatch.countDown();
        }
    }

    public void disconnect()
    {
        mRunning = false;
        mInitLatch.countDown();

        if (mClientSocket != null && !mTransferredSocketToRelay) {
            try {
                mClientSocket.close();
            } catch (IOException e) {
                e.printStackTrace();
            }
        }
    }
}
