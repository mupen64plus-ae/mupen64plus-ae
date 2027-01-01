package paulscode.android.mupen64plusae.netplay.TcpMessage;

import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

import paulscode.android.mupen64plusae.netplay.TcpServer;

public class SaveFileDataMessage implements TcpMessage {

    private static final int MAX_FILENAME_BYTES = 1000;
    private static final int MAX_SAVE_FILE_SIZE = 2 * 1024 * 1024;

    TcpServer mTcpServer;
    ByteBuffer mReceiveBuffer = ByteBuffer.allocate(MAX_FILENAME_BYTES);

    String mFileName = "";
    int mSizeOfFile;
    byte[] mFileData = null;

    public SaveFileDataMessage(TcpServer tcpServer) {
        mTcpServer = tcpServer;
        mReceiveBuffer.order(ByteOrder.BIG_ENDIAN);
        mReceiveBuffer.mark();
    }

    @Override
    public void parse(InputStream stream) throws IOException {

        // Variable size message, read until 0 is encountered.
        mReceiveBuffer.reset();

        while (true) {
            int data = stream.read();
            if (data == -1) {
                throw new EOFException("Stream closed while reading save file name");
            }
            if (data == 0) {
                break;
            }
            if (!mReceiveBuffer.hasRemaining()) {
                throw new IOException("Save file name exceeds maximum length");
            }
            mReceiveBuffer.put((byte) data);
        }

        mFileName = new String(mReceiveBuffer.array(), 0, mReceiveBuffer.position());

        // Read how many bytes of data are present
        int fileSizeBytes = 4;
        mReceiveBuffer.reset();

        int offset = 0;
        while (offset < fileSizeBytes) {
            int bytesRead = stream.read(mReceiveBuffer.array(), offset, fileSizeBytes - offset);
            if (bytesRead == -1) {
                throw new EOFException("Stream closed while reading save file size");
            }
            offset += bytesRead;
        }

        // Read remaining size
        mSizeOfFile = mReceiveBuffer.getInt();
        if (mSizeOfFile < 0 || mSizeOfFile > MAX_SAVE_FILE_SIZE) {
            throw new IOException("Invalid save file size: " + mSizeOfFile);
        }

        mFileData = new byte[mSizeOfFile];

        offset = 0;
        while (offset < mSizeOfFile) {
            int bytesRead = stream.read(mFileData, offset, mSizeOfFile - offset);
            if (bytesRead == -1) {
                throw new EOFException("Stream closed while reading save file data");
            }
            offset += bytesRead;
        }
    }

    @Override
    public void process() {
        mTcpServer.addFile(mFileName, mFileData);
    }
}
