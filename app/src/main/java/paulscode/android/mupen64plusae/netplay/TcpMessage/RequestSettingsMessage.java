package paulscode.android.mupen64plusae.netplay.TcpMessage;

import android.util.Log;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

import paulscode.android.mupen64plusae.netplay.TcpServer;

public class RequestSettingsMessage implements TcpMessage {

    TcpServer mTcpServer;
    ByteBuffer mOutboundByteBuffer = ByteBuffer.allocate(24);
    OutputStream mOutputStream;

    public RequestSettingsMessage(TcpServer tcpServer, OutputStream outputStream) {
        mTcpServer = tcpServer;
        mOutputStream = outputStream;
        mOutboundByteBuffer.order(ByteOrder.BIG_ENDIAN);
    }

    @Override
    public void parse(InputStream stream) throws IOException {
        // This is a header only message
    }

    private static final long SETTINGS_WAIT_TIMEOUT_MS = 30000L;

    @Override
    public void process() throws IOException {
        TcpServer.CoreSettings settings;
        try {
            settings = mTcpServer.waitForSettings(SETTINGS_WAIT_TIMEOUT_MS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            throw new IOException("Interrupted waiting for core settings", e);
        }

        if (settings == null) {
            Log.e("Netplay", "Timed out waiting for host core settings");
            throw new IOException("Timed out waiting for host core settings");
        }

        mOutboundByteBuffer.clear();
        mOutboundByteBuffer.putInt(settings.mCountPerOp);
        mOutboundByteBuffer.putInt(settings.mCountPerOpDenomPot);
        mOutboundByteBuffer.putInt(settings.mDisableExtraMem);
        mOutboundByteBuffer.putInt(settings.mSiDmADuration);
        mOutboundByteBuffer.putInt(settings.mEmuMode);
        mOutboundByteBuffer.putInt(settings.mNoCompiledJump);

        Log.i("Netplay", "Sending core settings: count_per_op=" + settings.mCountPerOp +
                " count_per_op_denom_pot=" + settings.mCountPerOpDenomPot +
                " disable_extra_mem=" + settings.mDisableExtraMem +
                " si_dma_duration=" + settings.mSiDmADuration +
                " emu_mode=" + settings.mEmuMode +
                " no_compiled_jump=" + settings.mNoCompiledJump);

        mOutputStream.write(mOutboundByteBuffer.array());
        mOutputStream.flush();
    }
}
