package paulscode.android.mupen64plusae.netplay.TcpMessage;

import android.util.Log;

import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

import paulscode.android.mupen64plusae.netplay.TcpServer;

public class PlayerRegistrationMessage implements TcpMessage {

    private static final int MESSAGE_SIZE = 8 - 1;
    private static final int NUM_PLAYERS = 4;
    TcpServer mTcpServer;
    ByteBuffer mReceiveBuffer = ByteBuffer.allocate(MESSAGE_SIZE);
    ByteBuffer mSendBuffer = ByteBuffer.allocate(2);
    OutputStream mOutputStream;
    int mBufferTarget;

    int mPlayer;
    int mPlugin;
    boolean mRawInput;
    int mRegistrationId;

    public PlayerRegistrationMessage(TcpServer tcpServer, OutputStream outputStream) {
        mTcpServer = tcpServer;
        mOutputStream = outputStream;
        mBufferTarget = tcpServer.getBufferTarget();
        mReceiveBuffer.order(ByteOrder.BIG_ENDIAN);
        mReceiveBuffer.mark();
        mSendBuffer.order(ByteOrder.BIG_ENDIAN);
        mSendBuffer.mark();
    }

    @Override
    public void parse(InputStream stream) throws IOException {

        int offset = 0;
        mReceiveBuffer.reset();
        while (offset < MESSAGE_SIZE) {
            int bytesRead = stream.read(mReceiveBuffer.array(), offset, MESSAGE_SIZE - offset);
            if (bytesRead == -1) {
                throw new EOFException("Stream closed while reading player registration");
            }
            offset += bytesRead;
        }

        mPlayer = mReceiveBuffer.get() & 0xFF;
        mPlugin = mReceiveBuffer.get() & 0xFF;
        mRawInput = mReceiveBuffer.get() != 0;
        mRegistrationId = mReceiveBuffer.getInt();
    }

    @Override
    public void process() throws IOException {

        mSendBuffer.reset();

        if (mPlayer >= NUM_PLAYERS) {
            Log.w("TcpServer", "Invalid player registration index: " + mPlayer);
            mSendBuffer.put((byte)0);
            mSendBuffer.put((byte)mTcpServer.getBufferTarget());
            mOutputStream.write(mSendBuffer.array());
            return;
        }

        TcpServer.PlayerData playerData = mTcpServer.getPlayerData(mPlayer);

        if (playerData == null) {
            //Only P1 can use mempak
            if (mPlayer > 0 && mPlugin == 2) {
                mPlugin = 1;
            }

            playerData = new TcpServer.PlayerData();
            playerData.mRegId = mRegistrationId;
            playerData.mPlugin = mPlugin;
            playerData.mRaw = mRawInput;
            mTcpServer.addPlayerData(mPlayer, playerData);

            mSendBuffer.put((byte)1);
            mSendBuffer.put((byte)mBufferTarget);

        } else {
            if (playerData.mRegId == mRegistrationId) {
                mSendBuffer.put((byte)1);
            } else {

                mSendBuffer.put((byte)0);
            }

            mSendBuffer.put((byte)mTcpServer.getBufferTarget());
        }

        mOutputStream.write(mSendBuffer.array());
    }
}
