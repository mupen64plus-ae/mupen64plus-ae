package paulscode.android.mupen64plusae.netplay;

import android.util.Log;

import java.io.IOException;
import java.net.ServerSocket;
import java.util.ArrayList;
import java.util.HashMap;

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
    String mGliden64Settings = "";
    HashMap<Integer, PlayerData> mReg = new HashMap<>();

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

    synchronized public void updateSettings(CoreSettings settings)
    {
        mSettings = settings;
        mCoreSettingsSet = true;
    }

    public void updateGliden64Settings(String settings)
    {
        mGliden64Settings = settings;
    }

    synchronized public CoreSettings getSettings()
    {
        if (!mCoreSettingsSet)
            return null;
        return mSettings;
    }

    public String getGliden64Settings()
    {
        return mGliden64Settings;
    }

    synchronized public byte[] getFile(String filename)
    {
        if (mFiles.containsKey(filename))
        {
            return mFiles.get(filename);
        }
        return null;
    }

    synchronized public void addFile(String filename, byte[] contents)
    {
        mFiles.put(filename, contents.clone());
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
    }

    synchronized public void removePlayer(int regId)
    {
        for (Integer player : mReg.keySet()) {
            if (mReg.get(player).mRegId == regId) {
                mReg.remove(player);
                break;
            }
        }

        mUdpServer.disconnectPlayer(regId);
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

    public void setPort(int port)
    {
        try {
            mServerSocket = new ServerSocket(port);
        } catch (IOException e) {
            Log.w("TcpServer", "Failed to bind TCP port " + port, e);
            if (port != 0) {
                try {
                    mServerSocket = new ServerSocket(0);
                } catch (IOException fallbackException) {
                    fallbackException.printStackTrace();
                    mServerSocket = null;
                    return;
                }
            } else {
                mServerSocket = null;
                return;
            }
        }
        mServerThread = new Thread(this::runTcpServer);
        mServerThread.start();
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
