package paulscode.android.mupen64plusae.netplay.room;

import android.util.Log;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.Socket;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

class NetplayRoomClientHandler
{
    public interface OnClientRegistered {

        /**
         * Called when a player registers
         * @param playerNumber Player number
         * @param deviceName Device name
         * @param regId Registration ID assigned to this client
         */
        void onClientRegistration(int playerNumber, String deviceName, int regId);

        /**
         * Called when a client leaves
         * @param playerNumber Player number
         * @param regId Registration ID assigned to this client
         */
        void onClientLeave(int playerNumber, int regId);

        /**
         * Called when we a get a room code
         * @param roomCode Room code
         */
        void onRoomCode(long roomCode);
    }

    static final String TAG = "ClientHandler";

    static final int ID_GET_ROOM_DATA = 0;
    static final int ID_REGISTER_TO_ROOM = 1;
    static final int ID_LEAVE_ROOM = 2;
    static final int ID_ONLINE_NETPLAY_ROOM = 101;
    static final int ID_SEND_ROOM_DATA = 3;
    static final int ID_SEND_REGISTRATION_DATA = 4;
    static final int ID_SEND_START_PLAY = 5;

    static final int SIZE_SEND_ROOM_DATA = 67;
    static final int SIZE_SEND_REGISTRATION_DATA = 132;
    static final int ID_SIZE = 4;

    static final int DEVICE_NAME_MAX = 30;
    static final int VIDEO_PLUGIN_MAX = 60;
    static final int RSP_PLUGIN_MAX = 60;
    static final int ROM_MD5_MAX = 33;

    static final int MAX_PLAYERS = 4;

    static final int NETPLAY_VERSION = 4;

    private final String mDeviceName;
    private final String mRomMd5;
    private final String mVideoPlugin;
    private final String mRspPlugin;
    private final int mRegId;
    private static final boolean[] sPlayerSlots = new boolean[MAX_PLAYERS + 1];
    private volatile int mServerPort;

    private final OnClientRegistered mOnClientRegistered;

    private final Socket mSocket;
    private volatile boolean mRunning = false;
    private final Object mSocketOutputSync = new Object();
    private OutputStream mSocketOutputStream;
    private InputStream mSocketInputStream;

    private final ByteBuffer mSendBuffer = ByteBuffer.allocate(300);
    private final ByteBuffer mReceiveBuffer = ByteBuffer.allocate(100);

    private int mCurrentPlayerNumber = -1;
    private boolean mClientRegistered = false;

    NetplayRoomClientHandler(String deviceName, String romMd5, String videoPlugin, String rspPlugin,
                             int regId, int serverPort, Socket socket, OnClientRegistered onClientRegistered)
    {
        mDeviceName = deviceName;
        mRomMd5 = romMd5;
        mVideoPlugin = videoPlugin;
        mRspPlugin = rspPlugin;
        mRegId = regId;
        mServerPort = serverPort;
        mSocket = socket;
        mOnClientRegistered = onClientRegistered;

        mSendBuffer.order(ByteOrder.BIG_ENDIAN);
        mSendBuffer.mark();
        mReceiveBuffer.order(ByteOrder.BIG_ENDIAN);
        mReceiveBuffer.mark();

        try {
            mSocketOutputStream = socket.getOutputStream();
            mSocketInputStream = socket.getInputStream();
            mRunning = true;
            Thread clientThread = new Thread(this::runClient);
            clientThread.start();
        } catch (IOException e) {
            e.printStackTrace();
            close();
        }
    }

    public void close()
    {
        mRunning = false;
        if (mSocket != null) {
            try {
                mSocket.close();
            } catch (IOException ignored) {
            }
        }
    }

    private void putString(String theString, int maxSize)
    {
        byte[] stringBytes = theString.getBytes(StandardCharsets.ISO_8859_1);
        byte[] sendStringBytes = new byte[maxSize];
        Arrays.fill(sendStringBytes, (byte)0);
        System.arraycopy(stringBytes, 0, sendStringBytes, 0, Math.min(stringBytes.length,
                sendStringBytes.length));
        sendStringBytes[sendStringBytes.length-1] = 0;
        mSendBuffer.put(sendStringBytes, 0, sendStringBytes.length);
    }

    private void handleGetRoomData() throws IOException
    {
        synchronized (mSocketOutputSync) {
            mSendBuffer.reset();
            // Message id
            mSendBuffer.putInt(ID_SEND_ROOM_DATA);

            // Netplay version
            mSendBuffer.putInt(NETPLAY_VERSION);

            // Device name, 30 bytes
            putString(mDeviceName, DEVICE_NAME_MAX);

            // Rom MD5, 33 bytes
            putString(mRomMd5, ROM_MD5_MAX);

            mSocketOutputStream.write(mSendBuffer.array(), 0, mSendBuffer.position());
        }
    }

    public static void resetPlayers()
    {
        synchronized (sPlayerSlots) {
            Arrays.fill(sPlayerSlots, false);
            // First player is reserved for server
            sPlayerSlots[1] = true;
        }
    }

    private static int allocateNextPlayer()
    {
        synchronized (sPlayerSlots) {
            for (int player = 2; player <= MAX_PLAYERS; ++player) {
                if (!sPlayerSlots[player]) {
                    sPlayerSlots[player] = true;
                    return player;
                }
            }
            return -1;
        }
    }

    private static void releasePlayer(int playerNumber)
    {
        synchronized (sPlayerSlots) {
            if (playerNumber >= 2 && playerNumber <= MAX_PLAYERS) {
                sPlayerSlots[playerNumber] = false;
            }
        }
    }

    private void handleRegisterToRoom() throws IOException
    {
        Log.i(TAG, "Requesting room registration");

        byte[] receiveDeviceNameBytes = new byte[DEVICE_NAME_MAX];

        int offset = 0;
        while (offset < DEVICE_NAME_MAX && mRunning) {
            int bytesRead = mSocketInputStream.read(receiveDeviceNameBytes, offset, DEVICE_NAME_MAX - offset);
            if (bytesRead == -1) {
                mRunning = false;
                return;
            }
            offset += bytesRead;
        }
        if (offset < DEVICE_NAME_MAX) {
            return;
        }

        int deviceNameEnd = 0;
        while (deviceNameEnd < receiveDeviceNameBytes.length && receiveDeviceNameBytes[deviceNameEnd] != 0) {
            ++deviceNameEnd;
        }

        String clientDeviceName = new String(receiveDeviceNameBytes, 0, deviceNameEnd, StandardCharsets.ISO_8859_1);

        synchronized (mSocketOutputSync) {

            // Player number (reuse existing slot if already registered on this connection)
            if (!mClientRegistered) {
                mCurrentPlayerNumber = allocateNextPlayer();
            }

            if (mCurrentPlayerNumber >= 2 && mCurrentPlayerNumber <= MAX_PLAYERS) {
                boolean newlyRegistered = !mClientRegistered;
                mClientRegistered = true;

                mSendBuffer.reset();
                // Message id
                mSendBuffer.putInt(ID_SEND_REGISTRATION_DATA);
                // Registration id
                mSendBuffer.putInt(mRegId);
                mSendBuffer.putInt(mCurrentPlayerNumber);
                // Server port
                mSendBuffer.putInt(mServerPort);

                // Video plugin, 60 bytes
                putString(mVideoPlugin, VIDEO_PLUGIN_MAX);

                // RSP plugin 60 bytes
                putString(mRspPlugin, RSP_PLUGIN_MAX);

                if (newlyRegistered) {
                    mOnClientRegistered.onClientRegistration(mCurrentPlayerNumber, clientDeviceName, mRegId);
                }
            } else {
                // Stop accepting registrations
                mSendBuffer.reset();
                // Message id
                mSendBuffer.putInt(ID_SEND_REGISTRATION_DATA);
                // Registration id
                mSendBuffer.putInt(0);
                mSendBuffer.putInt(0);
                // Server port
                mSendBuffer.putInt(0);
                // Video plugin, 60 bytes
                putString("dummy", VIDEO_PLUGIN_MAX);

                // RSP plugin 60 bytes
                putString("dummy", RSP_PLUGIN_MAX);
            }
            mSocketOutputStream.write(mSendBuffer.array(), 0, mSendBuffer.position());
        }
    }

    private void handleLeaveRoom()
    {
        int leavingPlayer = -1;
        synchronized (mSocketOutputSync) {
            if (mClientRegistered) {
                leavingPlayer = mCurrentPlayerNumber;
                mClientRegistered = false;
                mCurrentPlayerNumber = -1;
                releasePlayer(leavingPlayer);
            }
        }
        if (leavingPlayer != -1) {
            mOnClientRegistered.onClientLeave(leavingPlayer, mRegId);
        }
    }

    private void handleCode() throws IOException {
        int offset = 0;
        mReceiveBuffer.reset();
        while (offset < ID_SIZE && mRunning) {
            int bytesRead = mSocketInputStream.read(mReceiveBuffer.array(), offset, ID_SIZE - offset);
            if (bytesRead == -1) {
                mRunning = false;
                return;
            }
            offset += bytesRead;
        }
        if (offset < ID_SIZE) {
            return;
        }

        int code = mReceiveBuffer.getInt();
        long codeLong = code & 0xFFFFFFFFL;
        mOnClientRegistered.onRoomCode(codeLong);
    }

    public void sendStartAsync()
    {
        // Must run on a separate thread, running network operation on the main
        // thread leads to NetworkOnMainThreadException exceptions
        Thread registerThread = new Thread(this::sendStart);
        registerThread.setDaemon(true);
        registerThread.start();
    }

    private void sendStart()
    {
        synchronized (mSocketOutputSync) {
            if (mSocketOutputStream == null) {
                return;
            }
            mSendBuffer.reset();
            mSendBuffer.putInt(ID_SEND_START_PLAY);

            try {
                mSocketOutputStream.write(mSendBuffer.array(), 0, mSendBuffer.position());
            } catch (IOException e) {
                if (mRunning) {
                    e.printStackTrace();
                }
            }
        }
    }

    private void runClient()
    {
        try {
            while (mRunning)
            {
                // First read the whole message
                try {
                    int offset = 0;
                    mReceiveBuffer.reset();
                    int id;
                    while (offset < ID_SIZE && mRunning) {
                        int bytesRead = mSocketInputStream.read(mReceiveBuffer.array(), offset, ID_SIZE - offset);
                        offset += bytesRead != -1 ? bytesRead : 0;
                        if (bytesRead == -1) {
                            mRunning = false;
                        }
                    }

                    if (mRunning && offset == ID_SIZE) {
                        id = mReceiveBuffer.getInt();

                        Log.i(TAG, "Got message with id=" + id);

                        if (id == ID_GET_ROOM_DATA) {
                            handleGetRoomData();
                        }
                        else if (id == ID_REGISTER_TO_ROOM) {
                            handleRegisterToRoom();
                        }
                        else if (id == ID_LEAVE_ROOM) {
                            handleLeaveRoom();
                        }
                        else if (id == ID_ONLINE_NETPLAY_ROOM) {
                            handleCode();
                        } else {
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
            handleLeaveRoom();
            close();
            Log.i(TAG, "Socket has been closed");
        }
    }

    public void updateServerPort(int serverPort)
    {
        mServerPort = serverPort;
    }
}
