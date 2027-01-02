package paulscode.android.mupen64plusae.netplay;

import android.util.Log;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.Socket;

import paulscode.android.mupen64plusae.netplay.TcpMessage.MessageFactory;
import paulscode.android.mupen64plusae.netplay.TcpMessage.TcpMessage;

public class TcpClientHandler {

    private final TcpServer mServer;
    private final Socket mSocket;
    Thread mClientThread;
    volatile boolean mRunning = false;
    OutputStream mSocketOutputStream;
    InputStream mSocketInputStream;
    MessageFactory mMessageFactory;

    int mBufferTarget;

    TcpClientHandler(TcpServer server, int _buffer_target, Socket socket)
    {
        Log.i("TcpClientHandler", "New client connected");

        mServer = server;
        mSocket = socket;
        mBufferTarget = _buffer_target;

        try {
            socket.setTcpNoDelay(true);
            mSocketOutputStream = socket.getOutputStream();
            mSocketInputStream = socket.getInputStream();
            mMessageFactory = new MessageFactory(server, mSocketOutputStream);
            mRunning = true;
            mClientThread = new Thread(this::runClient);
            mClientThread.start();
        } catch (IOException e) {
            e.printStackTrace();
            close();
        }
    }

    void close()
    {
        mRunning = false;
        if (mSocket != null) {
            try {
                mSocket.close();
            } catch (IOException ignored) {
            }
        }
    }
    
    void runClient()
    {
        try {
            while (mRunning)
            {
                // First read the whole message
                try {
                    int id = mSocketInputStream.read();

                    Log.i("TcpClientHandler", "Received message id=" + id);

                    if (id == -1) {
                        mRunning = false;
                    }

                    if (id >= 0) {
                        TcpMessage message = mMessageFactory.getMessage(id);
                        if (message != null) {
                            message.parse(mSocketInputStream);
                            message.process();
                        } else {
                            mRunning = false;
                            break;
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
            close();
            mServer.removeClient(this);
        }
    }
}
