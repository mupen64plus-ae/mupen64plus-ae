package paulscode.android.mupen64plusae.netplay.TcpMessage;

import android.util.Log;

import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

import paulscode.android.mupen64plusae.netplay.TcpServer;

public class RequestSaveFileDataMessage implements TcpMessage {

    TcpServer mTcpServer;
    OutputStream mOutputStream;
    ByteBuffer mReceiveBuffer = ByteBuffer.allocate(1000);
    String mFileName = "";

    public RequestSaveFileDataMessage(TcpServer tcpServer, OutputStream outputStream) {
        mTcpServer = tcpServer;
        mOutputStream = outputStream;
        mReceiveBuffer.order(ByteOrder.BIG_ENDIAN);
        mReceiveBuffer.mark();
    }

    @Override
    public void parse(InputStream stream) throws IOException {

        mReceiveBuffer.reset();
        while (true) {
            int data = stream.read();
            if (data == -1) {
                throw new EOFException("Stream closed while reading requested save file name");
            }
            if (data == 0) {
                break;
            }
            if (!mReceiveBuffer.hasRemaining()) {
                throw new IOException("Requested save file name exceeds maximum length");
            }
            mReceiveBuffer.put((byte) data);
        }

        mFileName = new String(mReceiveBuffer.array(), 0, mReceiveBuffer.position());
    }

    private static final long SAVE_WAIT_TIMEOUT_MS = 30000L;

    @Override
    public void process() throws IOException {
        byte[] fileContents;
        try {
            fileContents = mTcpServer.waitForFile(mFileName, SAVE_WAIT_TIMEOUT_MS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            throw new IOException("Interrupted waiting for save file " + mFileName, e);
        }

        if (fileContents == null) {
            Log.e("Netplay", "Timed out waiting for save file contents for " + mFileName);
            throw new IOException("Timed out waiting for save file contents for " + mFileName);
        }

        Log.i("Netplay", "Sending " + fileContents.length + " bytes for " + mFileName);
        mOutputStream.write(fileContents);
        mOutputStream.flush();
    }
}
