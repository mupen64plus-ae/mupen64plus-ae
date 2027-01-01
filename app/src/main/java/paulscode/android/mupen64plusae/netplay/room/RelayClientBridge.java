package paulscode.android.mupen64plusae.netplay.room;

import android.util.Log;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.SocketAddress;
import java.net.SocketException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/**
 * Client-side bridge for np-room-manager Relay + ICE-style UDP hole punching.
 *
 * Exposes local loopback sockets for NetplayRoomClient (room TCP) and
 * mupen64plus-core (game TCP + game UDP on the same loopback port), tunneling
 * TCP streams through np-room-manager and automatically upgrading game UDP to
 * direct P2P via UDP hole punching with seamless relay fallback.
 */
public class RelayClientBridge {

    private static final String TAG = "RelayClientBridge";

    private final Socket mControlSocket;
    private final InputStream mControlIn;
    private final OutputStream mControlOut;
    private final Object mControlOutLock = new Object();

    private final SocketAddress mServerUdpAddr;
    private final int mRoomId;
    private final int mPeerId;
    private final int mPeerToken;
    private final InetAddress mLoopback = RelayProtocol.loopbackIpv4();

    private ServerSocket mLocalRoomServer;
    private ServerSocket mLocalGameTcpServer;
    private DatagramSocket mLocalGameUdpSocket;
    private DatagramSocket mExternalUdpSocket;
    private final Object mExternalUdpSendLock = new Object();

    private volatile Socket mLocalRoomClientSocket;
    private volatile Socket mLocalGameClientSocket;
    private volatile SocketAddress mCoreLocalUdpAddr;

    private volatile int mPunchSecret = 0;
    private volatile SocketAddress mHostDirectAddress = null;
    private volatile boolean mDirectPingRx = false;
    private volatile boolean mDirectAckRx = false;
    private volatile boolean mUseDirect = false;
    private volatile long mLastDirectRxMs = 0;
    private volatile long mLastPunchSentMs = 0;
    private volatile int mPunchAttempts = 0;
    private volatile boolean mPunchUnreachable = false;

    private volatile boolean mRunning = false;

    public RelayClientBridge(Socket controlSocket, InputStream controlIn, OutputStream controlOut,
                             InetAddress serverAddress, int serverPort,
                             int roomId, int peerId, int peerToken) {
        mControlSocket = controlSocket;
        mControlIn = controlIn;
        mControlOut = controlOut;
        mServerUdpAddr = new InetSocketAddress(serverAddress, serverPort);
        mRoomId = roomId;
        mPeerId = peerId;
        mPeerToken = peerToken;
    }

    public int getLocalRoomPort() {
        return mLocalRoomServer != null ? mLocalRoomServer.getLocalPort() : -1;
    }

    public int getLocalGamePort() {
        return mLocalGameTcpServer != null ? mLocalGameTcpServer.getLocalPort() : -1;
    }

    public boolean isUsingDirectUdp() {
        return mUseDirect;
    }

    public boolean start() {
        try {
            mControlSocket.setTcpNoDelay(true);
            mControlSocket.setKeepAlive(true);

            // 1. Local loopback room TCP listener
            mLocalRoomServer = new ServerSocket(0, 4, mLoopback);

            // 2. Local loopback game TCP + UDP on the EXACT same port (required by mupen64plus-core netplay.c)
            bindMatchingLocalGamePorts();

            // 3. External dual-stack UDP socket for server relay & direct P2P hole punching
            mExternalUdpSocket = new DatagramSocket();
            mExternalUdpSocket.setTrafficClass(32 << 2);
        } catch (IOException e) {
            Log.e(TAG, "Failed to initialize RelayClientBridge sockets", e);
            stop();
            return false;
        }

        mRunning = true;

        Thread tcpReader = new Thread(this::runControlTcpReadLoop, "RelayClientTcpRead");
        tcpReader.setDaemon(true);
        tcpReader.start();

        Thread roomAccept = new Thread(this::runLocalRoomAcceptLoop, "RelayClientRoomAccept");
        roomAccept.setDaemon(true);
        roomAccept.start();

        Thread gameTcpAccept = new Thread(this::runLocalGameTcpAcceptLoop, "RelayClientGameTcpAccept");
        gameTcpAccept.setDaemon(true);
        gameTcpAccept.start();

        Thread localUdpReader = new Thread(this::runLocalGameUdpReadLoop, "RelayClientLocalUdpRead");
        localUdpReader.setDaemon(true);
        localUdpReader.start();

        Thread extUdpReader = new Thread(this::runExternalUdpReadLoop, "RelayClientExtUdpRead");
        extUdpReader.setDaemon(true);
        extUdpReader.start();

        Thread punchThread = new Thread(this::runKeepaliveAndPunchLoop, "RelayClientPunch");
        punchThread.setDaemon(true);
        punchThread.start();

        Log.i(TAG, "Started RelayClientBridge (peerId=" + mPeerId
                + ", localRoomPort=" + getLocalRoomPort()
                + ", localGamePort=" + getLocalGamePort() + ")");
        return true;
    }

    private void bindMatchingLocalGamePorts() throws IOException {
        IOException lastError = null;
        for (int attempt = 0; attempt < 16; ++attempt) {
            ServerSocket tcp = new ServerSocket(0, 4, mLoopback);
            int port = tcp.getLocalPort();
            try {
                DatagramSocket udp = new DatagramSocket(port, mLoopback);
                mLocalGameTcpServer = tcp;
                mLocalGameUdpSocket = udp;
                return;
            } catch (SocketException e) {
                lastError = e;
                closeQuietly(tcp);
            }
        }
        throw lastError != null ? lastError : new IOException("Could not bind matching local TCP/UDP game port");
    }

    public void stop() {
        mRunning = false;

        closeQuietly(mLocalRoomServer);
        mLocalRoomServer = null;

        closeQuietly(mLocalGameTcpServer);
        mLocalGameTcpServer = null;

        closeQuietly(mLocalRoomClientSocket);
        mLocalRoomClientSocket = null;

        closeQuietly(mLocalGameClientSocket);
        mLocalGameClientSocket = null;

        if (mLocalGameUdpSocket != null) {
            mLocalGameUdpSocket.close();
            mLocalGameUdpSocket = null;
        }

        if (mExternalUdpSocket != null) {
            mExternalUdpSocket.close();
            mExternalUdpSocket = null;
        }

        closeQuietly(mControlSocket);
    }

    private boolean sendControlBytes(byte[] data, int offset, int length) {
        synchronized (mControlOutLock) {
            if (!mRunning || mControlOut == null) {
                return false;
            }
            try {
                mControlOut.write(data, offset, length);
                mControlOut.flush();
                return true;
            } catch (IOException e) {
                if (mRunning) {
                    Log.w(TAG, "Control TCP write failed: " + e.getMessage());
                }
                return false;
            }
        }
    }

    private void sendRelayTcpControl(int msgId, int channel) {
        byte[] buf = new byte[12];
        ByteBuffer bb = ByteBuffer.wrap(buf).order(ByteOrder.BIG_ENDIAN);
        bb.putInt(msgId);
        bb.putInt(mPeerId);
        bb.putInt(channel);
        sendControlBytes(buf, 0, buf.length);
    }

    private void sendRelayTcpData(int channel, byte[] payload, int length) {
        byte[] frame = new byte[16 + length];
        ByteBuffer bb = ByteBuffer.wrap(frame).order(ByteOrder.BIG_ENDIAN);
        bb.putInt(RelayProtocol.MSG_RELAY_TCP_DATA);
        bb.putInt(mPeerId);
        bb.putInt(channel);
        bb.putInt(length);
        bb.put(payload, 0, length);
        sendControlBytes(frame, 0, frame.length);
    }

    private void runLocalRoomAcceptLoop() {
        while (mRunning && mLocalRoomServer != null && !mLocalRoomServer.isClosed()) {
            try {
                Socket sock = mLocalRoomServer.accept();
                sock.setTcpNoDelay(true);
                closeQuietly(mLocalRoomClientSocket);
                mLocalRoomClientSocket = sock;

                sendRelayTcpControl(RelayProtocol.MSG_RELAY_TCP_OPEN, RelayProtocol.RELAY_CHANNEL_ROOM);

                Thread reader = new Thread(() -> runLocalTcpToRelayLoop(RelayProtocol.RELAY_CHANNEL_ROOM, sock),
                        "RelayClientRoomTx");
                reader.setDaemon(true);
                reader.start();
            } catch (IOException e) {
                if (mRunning) {
                    Log.w(TAG, "Local room accept ended: " + e.getMessage());
                }
                break;
            }
        }
    }

    private void runLocalGameTcpAcceptLoop() {
        while (mRunning && mLocalGameTcpServer != null && !mLocalGameTcpServer.isClosed()) {
            try {
                Socket sock = mLocalGameTcpServer.accept();
                sock.setTcpNoDelay(true);
                closeQuietly(mLocalGameClientSocket);
                mLocalGameClientSocket = sock;

                sendRelayTcpControl(RelayProtocol.MSG_RELAY_TCP_OPEN, RelayProtocol.RELAY_CHANNEL_GAME_TCP);

                Thread reader = new Thread(() -> runLocalTcpToRelayLoop(RelayProtocol.RELAY_CHANNEL_GAME_TCP, sock),
                        "RelayClientGameTcpTx");
                reader.setDaemon(true);
                reader.start();
            } catch (IOException e) {
                if (mRunning) {
                    Log.w(TAG, "Local game TCP accept ended: " + e.getMessage());
                }
                break;
            }
        }
    }

    private void runLocalTcpToRelayLoop(int channel, Socket sock) {
        byte[] buf = new byte[RelayProtocol.TCP_READ_CHUNK_SIZE];
        try {
            InputStream in = sock.getInputStream();
            while (mRunning) {
                int n = in.read(buf);
                if (n == -1) {
                    break;
                }
                if (n > 0) {
                    sendRelayTcpData(channel, buf, n);
                }
            }
        } catch (IOException ignored) {
        } finally {
            if (channel == RelayProtocol.RELAY_CHANNEL_ROOM && mLocalRoomClientSocket == sock) {
                mLocalRoomClientSocket = null;
            } else if (channel == RelayProtocol.RELAY_CHANNEL_GAME_TCP && mLocalGameClientSocket == sock) {
                mLocalGameClientSocket = null;
            }
            closeQuietly(sock);
            if (mRunning) {
                sendRelayTcpControl(RelayProtocol.MSG_RELAY_TCP_CLOSE, channel);
            }
        }
    }

    private void runControlTcpReadLoop() {
        byte[] hdr = new byte[32];
        byte[] dataBuf = new byte[RelayProtocol.MAX_RELAY_TCP_PAYLOAD];

        try {
            while (mRunning) {
                if (!RelayProtocol.readFully(mControlIn, hdr, 0, 4)) {
                    break;
                }
                int msgId = ByteBuffer.wrap(hdr, 0, 4).order(ByteOrder.BIG_ENDIAN).getInt();

                if (msgId == RelayProtocol.MSG_RELAY_TCP_DATA) {
                    if (!RelayProtocol.readFully(mControlIn, hdr, 0, 12)) {
                        break;
                    }
                    ByteBuffer bb = ByteBuffer.wrap(hdr, 0, 12).order(ByteOrder.BIG_ENDIAN);
                    int peerId = bb.getInt();
                    int channel = bb.getInt();
                    int payloadLen = bb.getInt();
                    if (payloadLen < 0 || payloadLen > RelayProtocol.MAX_RELAY_TCP_PAYLOAD) {
                        Log.e(TAG, "Invalid relay TCP payload length: " + payloadLen);
                        break;
                    }
                    if (payloadLen > 0 && !RelayProtocol.readFully(mControlIn, dataBuf, 0, payloadLen)) {
                        break;
                    }
                    if (peerId == mPeerId) {
                        writeToLocalChannel(channel, dataBuf, payloadLen);
                    }
                } else if (msgId == RelayProtocol.MSG_RELAY_TCP_CLOSE) {
                    if (!RelayProtocol.readFully(mControlIn, hdr, 0, 8)) {
                        break;
                    }
                    ByteBuffer bb = ByteBuffer.wrap(hdr, 0, 8).order(ByteOrder.BIG_ENDIAN);
                    int peerId = bb.getInt();
                    int channel = bb.getInt();
                    if (peerId == mPeerId) {
                        closeLocalChannel(channel);
                    }
                } else if (msgId == RelayProtocol.MSG_RELAY_PEER_UDP_ENDPOINT) {
                    if (!RelayProtocol.readFully(mControlIn, hdr, 0, 32)) {
                        break;
                    }
                    ByteBuffer bb = ByteBuffer.wrap(hdr, 0, 32).order(ByteOrder.BIG_ENDIAN);
                    int peerId = bb.getInt();
                    int family = bb.getInt();
                    byte[] raw16 = new byte[16];
                    bb.get(raw16);
                    int port = bb.getInt();
                    int punchSecret = bb.getInt();
                    if (peerId == 0) {
                        handleHostUdpEndpoint(family, raw16, port, punchSecret);
                    }
                } else if (msgId == RelayProtocol.MSG_RELAY_TCP_OPEN) {
                    // Server shouldn't send OPEN to client; drain 8 bytes cleanly
                    if (!RelayProtocol.readFully(mControlIn, hdr, 0, 8)) {
                        break;
                    }
                } else {
                    Log.w(TAG, "Unexpected relay client control message id=" + msgId);
                    break;
                }
            }
        } catch (IOException e) {
            if (mRunning) {
                Log.w(TAG, "Relay client control TCP ended: " + e.getMessage());
            }
        } finally {
            stop();
        }
    }

    private void writeToLocalChannel(int channel, byte[] data, int length) {
        Socket target = (channel == RelayProtocol.RELAY_CHANNEL_ROOM)
                ? mLocalRoomClientSocket : mLocalGameClientSocket;
        if (target == null) {
            return;
        }
        try {
            OutputStream out = target.getOutputStream();
            out.write(data, 0, length);
            out.flush();
        } catch (IOException e) {
            closeLocalChannel(channel);
        }
    }

    private void closeLocalChannel(int channel) {
        if (channel == RelayProtocol.RELAY_CHANNEL_ROOM) {
            Socket s = mLocalRoomClientSocket;
            mLocalRoomClientSocket = null;
            closeQuietly(s);
        } else if (channel == RelayProtocol.RELAY_CHANNEL_GAME_TCP) {
            Socket s = mLocalGameClientSocket;
            mLocalGameClientSocket = null;
            closeQuietly(s);
        }
    }

    private void handleHostUdpEndpoint(int family, byte[] raw16, int port, int punchSecret) {
        if (port <= 0 || port > 65535) {
            return;
        }
        InetAddress addr = RelayProtocol.parseEndpointAddress(family, raw16);
        if (addr == null) {
            return;
        }
        mPunchSecret = punchSecret;
        mHostDirectAddress = new InetSocketAddress(addr, port);
        mPunchAttempts = 0;
        mPunchUnreachable = false;
        Log.i(TAG, "Received host UDP endpoint: " + addr.getHostAddress() + ":" + port);

        sendPunchPacket(RelayProtocol.UDP_TYPE_PUNCH_PING);
    }

    private void sendExternalUdp(byte[] data, SocketAddress target) {
        if (target == null || !mRunning) {
            return;
        }
        DatagramSocket sock = mExternalUdpSocket;
        if (sock == null || sock.isClosed()) {
            return;
        }
        synchronized (mExternalUdpSendLock) {
            try {
                sock.send(new DatagramPacket(data, data.length, target));
            } catch (IOException ignored) {
            }
        }
    }

    private void sendPunchPacket(byte type) {
        SocketAddress target = mHostDirectAddress;
        int secret = mPunchSecret;
        if (target == null || secret == 0 || !mRunning || mPunchUnreachable) {
            return;
        }
        DatagramSocket sock = mExternalUdpSocket;
        if (sock == null || sock.isClosed()) {
            return;
        }
        byte[] pkt = RelayProtocol.buildUdpPacket(type, mRoomId, mPeerId, secret, null, 0, 0);
        synchronized (mExternalUdpSendLock) {
            try {
                sock.send(new DatagramPacket(pkt, pkt.length, target));
                mLastPunchSentMs = System.currentTimeMillis();
            } catch (IOException e) {
                // Cross-family unreachable; stay seamlessly on relay
                mPunchUnreachable = true;
            }
        }
    }

    private void runLocalGameUdpReadLoop() {
        byte[] buf = new byte[RelayProtocol.MAX_UDP_PACKET_SIZE];
        DatagramPacket pkt = new DatagramPacket(buf, buf.length);

        while (mRunning && mLocalGameUdpSocket != null && !mLocalGameUdpSocket.isClosed()) {
            try {
                pkt.setLength(buf.length);
                mLocalGameUdpSocket.receive(pkt);
                int len = pkt.getLength();
                if (len <= 0) {
                    continue;
                }
                mCoreLocalUdpAddr = pkt.getSocketAddress();

                long now = System.currentTimeMillis();
                SocketAddress directTarget = mHostDirectAddress;
                int secret = mPunchSecret;

                if (mUseDirect && directTarget != null && secret != 0
                        && (now - mLastDirectRxMs) < RelayProtocol.UDP_DIRECT_STALE_TIMEOUT_MS) {
                    byte[] directPkt = RelayProtocol.buildUdpPacket(
                            RelayProtocol.UDP_TYPE_DIRECT_DATA, mRoomId, mPeerId, secret, buf, 0, len);
                    sendExternalUdp(directPkt, directTarget);
                } else {
                    byte[] relayPkt = RelayProtocol.buildUdpPacket(
                            RelayProtocol.UDP_TYPE_RELAY_DATA, mRoomId, mPeerId, mPeerToken, buf, 0, len);
                    sendExternalUdp(relayPkt, mServerUdpAddr);
                }
            } catch (IOException e) {
                if (mRunning) {
                    Log.w(TAG, "Local game UDP reader ended: " + e.getMessage());
                }
                break;
            }
        }
    }

    private void forwardUdpPayloadToCore(byte[] data, int offset, int length) {
        SocketAddress coreAddr = mCoreLocalUdpAddr;
        DatagramSocket localSock = mLocalGameUdpSocket;
        if (coreAddr == null || localSock == null || localSock.isClosed() || length <= 0) {
            return;
        }
        try {
            localSock.send(new DatagramPacket(data, offset, length, coreAddr));
        } catch (IOException ignored) {
        }
    }

    private void runExternalUdpReadLoop() {
        byte[] buf = new byte[RelayProtocol.MAX_UDP_PACKET_SIZE];
        DatagramPacket pkt = new DatagramPacket(buf, buf.length);

        while (mRunning && mExternalUdpSocket != null && !mExternalUdpSocket.isClosed()) {
            try {
                pkt.setLength(buf.length);
                mExternalUdpSocket.receive(pkt);
                int len = pkt.getLength();
                if (!RelayProtocol.hasUdpMagic(buf, len)) {
                    continue;
                }

                byte type = buf[4];
                if (type == RelayProtocol.UDP_TYPE_REGISTER_ACK) {
                    continue;
                }
                if (len < RelayProtocol.UDP_HEADER_SIZE) {
                    continue;
                }

                ByteBuffer bb = ByteBuffer.wrap(buf, 5, 12).order(ByteOrder.BIG_ENDIAN);
                int roomId = bb.getInt();
                int peerId = bb.getInt();
                int token = bb.getInt();

                if (roomId != mRoomId || peerId != mPeerId) {
                    continue;
                }

                if (type == RelayProtocol.UDP_TYPE_RELAY_DATA) {
                    if (token != mPeerToken) {
                        continue;
                    }
                    int payloadLen = len - RelayProtocol.UDP_HEADER_SIZE;
                    forwardUdpPayloadToCore(buf, RelayProtocol.UDP_HEADER_SIZE, payloadLen);
                } else if (type == RelayProtocol.UDP_TYPE_PUNCH_PING
                        || type == RelayProtocol.UDP_TYPE_PUNCH_ACK
                        || type == RelayProtocol.UDP_TYPE_DIRECT_DATA) {
                    int secret = mPunchSecret;
                    if (secret == 0 || token != secret) {
                        continue;
                    }

                    mHostDirectAddress = pkt.getSocketAddress();
                    mLastDirectRxMs = System.currentTimeMillis();

                    if (type == RelayProtocol.UDP_TYPE_PUNCH_PING) {
                        mDirectPingRx = true;
                        sendPunchPacket(RelayProtocol.UDP_TYPE_PUNCH_ACK);
                        if (mDirectAckRx && !mUseDirect) {
                            mUseDirect = true;
                            Log.i(TAG, "Upgraded client UDP to direct P2P with host: " + mHostDirectAddress);
                        }
                    } else if (type == RelayProtocol.UDP_TYPE_PUNCH_ACK) {
                        mDirectAckRx = true;
                        if (!mUseDirect) {
                            mUseDirect = true;
                            Log.i(TAG, "Upgraded client UDP to direct P2P with host: " + mHostDirectAddress);
                        }
                    } else {
                        if (!mUseDirect) {
                            mUseDirect = true;
                            Log.i(TAG, "Upgraded client UDP to direct P2P with host (data): " + mHostDirectAddress);
                        }
                        int payloadLen = len - RelayProtocol.UDP_HEADER_SIZE;
                        forwardUdpPayloadToCore(buf, RelayProtocol.UDP_HEADER_SIZE, payloadLen);
                    }
                }
            } catch (IOException e) {
                if (mRunning) {
                    Log.w(TAG, "External UDP reader ended: " + e.getMessage());
                }
                break;
            }
        }
    }

    private void runKeepaliveAndPunchLoop() {
        long lastRegSentMs = 0;
        int fastRegCount = 0;

        while (mRunning) {
            long now = System.currentTimeMillis();
            long regInterval = (fastRegCount < 3) ? 400 : RelayProtocol.UDP_REGISTER_INTERVAL_MS;
            if (now - lastRegSentMs >= regInterval) {
                byte[] reg = RelayProtocol.buildUdpPacket(
                        RelayProtocol.UDP_TYPE_REGISTER, mRoomId, mPeerId, mPeerToken, null, 0, 0);
                sendExternalUdp(reg, mServerUdpAddr);
                lastRegSentMs = now;
                ++fastRegCount;
            }

            if (mHostDirectAddress != null && mPunchSecret != 0 && !mPunchUnreachable) {
                if (mUseDirect) {
                    if (now - mLastDirectRxMs >= RelayProtocol.UDP_DIRECT_STALE_TIMEOUT_MS) {
                        mUseDirect = false;
                        mPunchAttempts = 0;
                        Log.w(TAG, "Direct P2P UDP stalled with host, falling back to relay");
                    } else if (now - mLastPunchSentMs >= RelayProtocol.UDP_DIRECT_KEEPALIVE_MS) {
                        sendPunchPacket(RelayProtocol.UDP_TYPE_PUNCH_PING);
                    }
                } else if (mPunchAttempts < RelayProtocol.UDP_MAX_PUNCH_ATTEMPTS
                        && (now - mLastPunchSentMs) >= RelayProtocol.UDP_PUNCH_INTERVAL_MS) {
                    mPunchAttempts++;
                    sendPunchPacket(RelayProtocol.UDP_TYPE_PUNCH_PING);
                }
            }

            try {
                Thread.sleep(100);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                break;
            }
        }
    }

    private static void closeQuietly(Socket socket) {
        if (socket != null) {
            try {
                socket.close();
            } catch (IOException ignored) {
            }
        }
    }

    private static void closeQuietly(ServerSocket serverSocket) {
        if (serverSocket != null) {
            try {
                serverSocket.close();
            } catch (IOException ignored) {
            }
        }
    }
}
