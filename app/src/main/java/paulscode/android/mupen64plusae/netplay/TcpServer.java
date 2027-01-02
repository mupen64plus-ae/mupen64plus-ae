package paulscode.android.mupen64plusae.netplay;

import android.util.Log;

import java.io.IOException;
import java.net.ServerSocket;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Set;

@SuppressWarnings("SameParameterValue")
public class TcpServer {

    public static class PlayerData {
        public int mRegId;
        public int mPlugin;
        public boolean mRaw;
    }

    public static class CoreSettings {
        public int mCountPerOp;
        public int mCountPerOpDenomPot;
        public int mDisableExtraMem;
        public int mSiDmADuration;
        public int mEmuMode;
        public int mNoCompiledJump;
    }

    HashMap<String, byte[]> mFiles = new HashMap<>();
    CoreSettings mSettings = new CoreSettings();
    boolean mCoreSettingsSet = false;
    HashMap<Integer, PlayerData> mReg = new HashMap<>();
    final Set<Integer> mExpectedRegIds = new HashSet<>();

    int mBufferTarget;

    ServerSocket mServerSocket;
    Thread mServerThread;
    volatile boolean mRunning = true;

    UdpServer mUdpServer;

    final ArrayList<TcpClientHandler> mClients = new ArrayList<>();

    TcpServer(int _buffer_target, UdpServer udpServer)
    {
        mBufferTarget = _buffer_target;
        mUdpServer = udpServer;
    }

    synchronized public void addExpectedPlayer(int regId)
    {
        if (regId != 0) {
            mExpectedRegIds.add(regId);
            notifyAll();
        }
    }

    synchronized public void removeExpectedPlayer(int regId)
    {
        if (mExpectedRegIds.remove(regId)) {
            notifyAll();
        }
    }

    synchronized public void updateSettings(CoreSettings settings)
    {
        CoreSettings copy = new CoreSettings();
        copy.mCountPerOp = settings.mCountPerOp;
        copy.mCountPerOpDenomPot = settings.mCountPerOpDenomPot;
        copy.mDisableExtraMem = settings.mDisableExtraMem;
        copy.mSiDmADuration = settings.mSiDmADuration;
        copy.mEmuMode = settings.mEmuMode;
        copy.mNoCompiledJump = settings.mNoCompiledJump;
        mSettings = copy;
        mCoreSettingsSet = true;
        notifyAll();
    }

    synchronized public CoreSettings getSettings()
    {
        if (!mCoreSettingsSet)
            return null;
        return mSettings;
    }

    synchronized public CoreSettings waitForSettings(long timeoutMs) throws InterruptedException
    {
        long deadlineMs = System.currentTimeMillis() + timeoutMs;
        while (!mCoreSettingsSet && mRunning) {
            long remainingMs = deadlineMs - System.currentTimeMillis();
            if (remainingMs <= 0) {
                break;
            }
            wait(remainingMs);
        }
        return mCoreSettingsSet ? mSettings : null;
    }

    synchronized public byte[] getFile(String filename)
    {
        if (mFiles.containsKey(filename))
        {
            return mFiles.get(filename);
        }
        return null;
    }

    synchronized public byte[] waitForFile(String filename, long timeoutMs) throws InterruptedException
    {
        long deadlineMs = System.currentTimeMillis() + timeoutMs;
        while (!mFiles.containsKey(filename) && mRunning) {
            long remainingMs = deadlineMs - System.currentTimeMillis();
            if (remainingMs <= 0) {
                break;
            }
            wait(remainingMs);
        }
        return mFiles.get(filename);
    }

    synchronized public void addFile(String filename, byte[] contents)
    {
        mFiles.put(filename, contents.clone());
        notifyAll();
    }

    synchronized public PlayerData getPlayerData(int player)
    {
        if (mReg.containsKey(player)) {
            return mReg.get(player);
        }

        return null;
    }

    synchronized public void addPlayerData(int player, PlayerData playerData)
    {
        mReg.put(player, playerData);

        mUdpServer.registerPlayer(playerData.mRegId, player, playerData.mPlugin);
        notifyAll();
    }

    private boolean areAllExpectedPlayersRegisteredLocked()
    {
        for (Integer expectedRegId : mExpectedRegIds) {
            boolean found = false;
            for (PlayerData playerData : mReg.values()) {
                if (playerData.mRegId == expectedRegId) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                return false;
            }
        }
        return true;
    }

    synchronized public void waitForExpectedPlayers(long timeoutMs) throws InterruptedException
    {
        long deadlineMs = System.currentTimeMillis() + timeoutMs;
        while (mRunning && !areAllExpectedPlayersRegisteredLocked()) {
            long remainingMs = deadlineMs - System.currentTimeMillis();
            if (remainingMs <= 0) {
                Log.w("TcpServer", "Timed out waiting for all lobby players to complete TCP registration");
                break;
            }
            wait(remainingMs);
        }
    }

    synchronized public void removePlayer(int regId)
    {
        for (Integer player : mReg.keySet()) {
            if (mReg.get(player).mRegId == regId) {
                mReg.remove(player);
                break;
            }
        }
        mExpectedRegIds.remove(regId);

        mUdpServer.disconnectPlayer(regId);
        notifyAll();
    }

    private void runTcpServer() {

        while (mRunning) {
            try {
                Log.i("TcpServer", "Listening for messages in port " + mServerSocket.getLocalPort());
                TcpClientHandler client = new TcpClientHandler(this, mBufferTarget, mServerSocket.accept());
                synchronized (mClients) {
                    mClients.add(client);
                }
            } catch (IOException e) {
                if (mRunning) {
                    e.printStackTrace();
                }
                mRunning = false;
            }
        }
    }

    void removeClient(TcpClientHandler client) {
        synchronized (mClients) {
            mClients.remove(client);
        }
    }

    public boolean bindPort(int port)
    {
        closeSocket();
        try {
            mServerSocket = new ServerSocket(port);
            return true;
        } catch (IOException e) {
            Log.w("TcpServer", "Failed to bind TCP port " + port, e);
            mServerSocket = null;
            return false;
        }
    }

    public void closeSocket()
    {
        if (mServerSocket != null) {
            try {
                mServerSocket.close();
            } catch (IOException ignored) {
            }
            mServerSocket = null;
        }
    }

    public void startAcceptLoop()
    {
        if (mServerSocket != null && mServerThread == null) {
            mServerThread = new Thread(this::runTcpServer);
            mServerThread.start();
        }
    }

    public void setPort(int port)
    {
        if (!bindPort(port)) {
            if (port != 0 && !bindPort(0)) {
                return;
            } else if (port == 0) {
                return;
            }
        }
        startAcceptLoop();
    }

    public int getPort()
    {
        return mServerSocket != null ? mServerSocket.getLocalPort() : -1;
    }

    public int getBufferTarget()
    {
        return mBufferTarget;
    }

    public void stopServer() {
        try {
            mRunning = false;
            synchronized (this) {
                notifyAll();
            }
            if (mServerSocket != null) {
                mServerSocket.close();
            }
            ArrayList<TcpClientHandler> clientsCopy;
            synchronized (mClients) {
                clientsCopy = new ArrayList<>(mClients);
                mClients.clear();
            }
            for (TcpClientHandler client : clientsCopy) {
                client.close();
            }
            if (mServerThread != null) {
                mServerThread.join();
            }
        } catch (IOException|InterruptedException e) {
            e.printStackTrace();
        }
    }

    public void waitForServerToEnd() {
        try {
            if (mServerThread != null) {
                mServerThread.join();
            }
            Log.i("TcpServer", "Server thread finished");
        } catch (InterruptedException e) {
            e.printStackTrace();
        }
    }
}
