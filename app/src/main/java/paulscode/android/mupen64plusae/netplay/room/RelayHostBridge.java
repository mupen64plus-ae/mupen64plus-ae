package paulscode.android.mupen64plusae.netplay.room;

import android.util.Log;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.net.SocketAddress;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/**
 * Host-side bridge for np-room-manager Relay + ICE-style UDP hole punching.
 *
 * Bridges multiplexed TCP channels (Room Lobby + Core TCP) from np-room-manager
 * to the host's local loopback NetplayRoomServer and TcpServer, and forwards UDP
 * game packets to the host's local UdpServer using direct P2P hole-punched UDP
 * whenever possible with seamless automatic fallback to np-room-manager UDP relay.
 */
public class RelayHostBridge {

    private static final String TAG = "RelayHostBridge";
    private static final int CONNECT_TIMEOUT_MS = 5000;
    private static final int HANDSHAKE_TIMEOUT_SEC = 10;

    public interface Callback {
        void onVersionMismatch();
        void onRoomCode(long roomCode);
        void onDisconnected();
    }

    private static final class PeerUdpState {
        final int peerId;
        volatile int punchSecret;
        volatile SocketAddress directAddress;
        volatile boolean directPingRx = false;
        volatile boolean directAckRx = false;
        volatile boolean useDirect = false;
        volatile long lastDirectRxMs = 0;
        volatile long lastPunchSentMs = 0;
        volatile int punchAttempts = 0;
        volatile boolean punchUnreachable = false;
        DatagramSocket localLoopbackSocket;
        Thread localReaderThread;

        PeerUdpState(int peerId) {
            this.peerId = peerId;
        }
    }

    private final List<InetAddress> mServerAddresses;
    private final int mServerPort;
    private final int mLocalRoomPort;
    private final int mLocalGamePort;
    private final InetAddress mLoopback = RelayProtocol.loopbackIpv4();

    private Callback mCallback;
    private volatile boolean mRunning = false;

    private InetAddress mConnectedServerAddr;
    private SocketAddress mServerUdpAddr;
    private Socket mControlSocket;
    private InputStream mControlIn;
    private OutputStream mControlOut;
    private final Object mControlOutLock = new Object();

    private DatagramSocket mExternalUdpSocket;
    private final Object mExternalUdpSendLock = new Object();

    private volatile int mRoomId = 0;
    private volatile int mHostToken = 0;

    private final CountDownLatch mInitLatch = new CountDownLatch(1);
    private volatile boolean mInitSuccess = false;
    private final CountDownLatch mRelayRegLatch = new CountDownLatch(1);
    private volatile boolean mRelayRegSuccess = false;

    // Key: (((long) peerId) << 32) | (channel & 0xFFFFFFFFL)
    private final ConcurrentHashMap<Long, Socket> mLocalTcpSockets = new ConcurrentHashMap<>();
    private final ConcurrentHashMap<Integer, PeerUdpState> mPeerUdpStates = new ConcurrentHashMap<>();

    public RelayHostBridge(List<InetAddress> serverAddresses, int serverPort,
                           int localRoomPort, int localGamePort) {
        mServerAddresses = new ArrayList<>(serverAddresses);
        mServerPort = serverPort;
        mLocalRoomPort = localRoomPort;
        mLocalGamePort = localGamePort;
    }

    public long getRoomCodeUnsigned() {
        return mRoomId & 0xFFFFFFFFL;
    }

    /**
     * Connects to np-room-manager, registers a relay room, starts UDP registration
     * and hole-punching, and returns true once a valid room code has been obtained.
     */
    public boolean start(Callback callback) {
        mCallback = callback;

        if (!connectControlSocket()) {
            return false;
        }

        try {
            mExternalUdpSocket = new DatagramSocket();
            mExternalUdpSocket.setTrafficClass(32 << 2);
        } catch (IOException e) {
            Log.e(TAG, "Failed to open external UDP socket", e);
            stop();
            return false;
        }

        mRunning = true;

        Thread tcpReader = new Thread(this::runControlTcpReadLoop, "RelayHostTcpRead");
        tcpReader.setDaemon(true);
        tcpReader.start();

        // 1. INIT_SESSION
        if (!sendInitSession()) {
            stop();
            return false;
        }
        try {
            if (!mInitLatch.await(HANDSHAKE_TIMEOUT_SEC, TimeUnit.SECONDS) || !mInitSuccess || !mRunning) {
                stop();
                return false;
            }
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            stop();
            return false;
        }

        // 2. REGISTER_NP_SERVER_RELAY
        if (!sendRegisterRelay()) {
            stop();
            return false;
        }
        try {
            if (!mRelayRegLatch.await(HANDSHAKE_TIMEOUT_SEC, TimeUnit.SECONDS) || !mRelayRegSuccess || !mRunning) {
                stop();
                return false;
            }
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            stop();
            return false;
        }

        // 3. Start external UDP reader & keepalive/hole-puncher
        Thread udpReader = new Thread(this::runExternalUdpReadLoop, "RelayHostUdpRead");
        udpReader.setDaemon(true);
        udpReader.start();

        Thread keepaliveThread = new Thread(this::runKeepaliveAndPunchLoop, "RelayHostPunch");
        keepaliveThread.setDaemon(true);
        keepaliveThread.start();

        if (mCallback != null) {
            mCallback.onRoomCode(getRoomCodeUnsigned());
        }
        return true;
    }

    /**
     * Notify np-room-manager that gameplay has started (blocks new lobby joins
     * while keeping active relayed game TCP and UDP/P2P channels running).
     */
    public void notifyGameStartedAsync() {
        Thread t = new Thread(() -> {
            if (!mRunning) {
                return;
            }
            byte[] buf = new byte[4];
            ByteBuffer.wrap(buf).order(ByteOrder.BIG_ENDIAN).putInt(RelayProtocol.MSG_NP_SERVER_GAME_STARTED);
            sendControlBytes(buf, 0, buf.length);
        }, "RelayHostGameStarted");
        t.setDaemon(true);
        t.start();
    }

    public void stop() {
        mRunning = false;
        mInitLatch.countDown();
        mRelayRegLatch.countDown();

        closeQuietly(mControlSocket);
        mControlSocket = null;

        if (mExternalUdpSocket != null) {
            mExternalUdpSocket.close();
            mExternalUdpSocket = null;
        }

        for (Socket s : mLocalTcpSockets.values()) {
            closeQuietly(s);
        }
        mLocalTcpSockets.clear();

        for (PeerUdpState peer : mPeerUdpStates.values()) {
            synchronized (peer) {
                if (peer.localLoopbackSocket != null) {
                    peer.localLoopbackSocket.close();
                    peer.localLoopbackSocket = null;
                }
            }
        }
        mPeerUdpStates.clear();
    }

    private boolean connectControlSocket() {
        for (InetAddress candidate : mServerAddresses) {
            if (candidate == null) {
                continue;
            }
            Socket socket = new Socket();
            try {
                socket.setTcpNoDelay(true);
                socket.setKeepAlive(true);
                socket.connect(new InetSocketAddress(candidate, mServerPort), CONNECT_TIMEOUT_MS);
                mConnectedServerAddr = candidate;
                mServerUdpAddr = new InetSocketAddress(candidate, mServerPort);
                mControlSocket = socket;
                mControlIn = socket.getInputStream();
                mControlOut = socket.getOutputStream();
                Log.i(TAG, "Connected relay control TCP to " + candidate.getHostAddress() + ":" + mServerPort);
                return true;
            } catch (IOException e) {
                Log.w(TAG, "Relay control connect failed for " + candidate.getHostAddress() + ": " + e.getMessage());
                closeQuietly(socket);
            }
        }
        return false;
    }

    private boolean sendControlBytes(byte[] data, int offset, int length) {
        synchronized (mControlOutLock) {
            if (mControlOut == null || !mRunning && mInitLatch.getCount() == 0 && mRelayRegLatch.getCount() == 0) {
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

    private boolean sendInitSession() {
        byte[] buf = new byte[8];
        ByteBuffer bb = ByteBuffer.wrap(buf).order(ByteOrder.BIG_ENDIAN);
        bb.putInt(RelayProtocol.MSG_INIT_SESSION);
        bb.putInt(OnlineNetplayHandler.ONLINE_NETPLAY_VERSION);
        return sendControlBytes(buf, 0, buf.length);
    }

    private boolean sendRegisterRelay() {
        byte[] buf = new byte[4];
        ByteBuffer.wrap(buf).order(ByteOrder.BIG_ENDIAN).putInt(RelayProtocol.MSG_REGISTER_NP_SERVER_RELAY);
        return sendControlBytes(buf, 0, buf.length);
    }

    private void sendRelayTcpClose(int peerId, int channel) {
        byte[] buf = new byte[12];
        ByteBuffer bb = ByteBuffer.wrap(buf).order(ByteOrder.BIG_ENDIAN);
        bb.putInt(RelayProtocol.MSG_RELAY_TCP_CLOSE);
        bb.putInt(peerId);
        bb.putInt(channel);
        sendControlBytes(buf, 0, buf.length);
    }

    private void sendRelayTcpData(int peerId, int channel, byte[] payload, int length) {
        byte[] frame = new byte[16 + length];
        ByteBuffer bb = ByteBuffer.wrap(frame).order(ByteOrder.BIG_ENDIAN);
        bb.putInt(RelayProtocol.MSG_RELAY_TCP_DATA);
        bb.putInt(peerId);
        bb.putInt(channel);
        bb.putInt(length);
        bb.put(payload, 0, length);
        sendControlBytes(frame, 0, frame.length);
    }

    private static long streamKey(int peerId, int channel) {
        return (((long) peerId) << 32) | (channel & 0xFFFFFFFFL);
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

                if (msgId == RelayProtocol.MSG_INIT_SESSION_RESPONSE) {
                    if (!RelayProtocol.readFully(mControlIn, hdr, 0, 4)) {
                        break;
                    }
                    boolean ok = ByteBuffer.wrap(hdr, 0, 4).order(ByteOrder.BIG_ENDIAN).getInt() != 0;
                    mInitSuccess = ok;
                    mInitLatch.countDown();
                    if (!ok) {
                        if (mCallback != null) {
                            mCallback.onVersionMismatch();
                        }
                        break;
                    }
                } else if (msgId == RelayProtocol.MSG_REGISTER_NP_SERVER_RELAY_RESPONSE) {
                    if (!RelayProtocol.readFully(mControlIn, hdr, 0, 8)) {
                        break;
                    }
                    ByteBuffer bb = ByteBuffer.wrap(hdr, 0, 8).order(ByteOrder.BIG_ENDIAN);
                    int roomId = bb.getInt();
                    int hostToken = bb.getInt();
                    mRoomId = roomId;
                    mHostToken = hostToken;
                    mRelayRegSuccess = (roomId != 0 && hostToken != 0);
                    mRelayRegLatch.countDown();
                    if (!mRelayRegSuccess) {
                        break;
                    }
                } else if (msgId == RelayProtocol.MSG_RELAY_TCP_OPEN) {
                    if (!RelayProtocol.readFully(mControlIn, hdr, 0, 8)) {
                        break;
                    }
                    ByteBuffer bb = ByteBuffer.wrap(hdr, 0, 8).order(ByteOrder.BIG_ENDIAN);
                    int peerId = bb.getInt();
                    int channel = bb.getInt();
                    handleRelayTcpOpen(peerId, channel);
                } else if (msgId == RelayProtocol.MSG_RELAY_TCP_CLOSE) {
                    if (!RelayProtocol.readFully(mControlIn, hdr, 0, 8)) {
                        break;
                    }
                    ByteBuffer bb = ByteBuffer.wrap(hdr, 0, 8).order(ByteOrder.BIG_ENDIAN);
                    int peerId = bb.getInt();
                    int channel = bb.getInt();
                    handleRelayTcpClose(peerId, channel);
                } else if (msgId == RelayProtocol.MSG_RELAY_TCP_DATA) {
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
                    handleRelayTcpData(peerId, channel, dataBuf, payloadLen);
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
                    handlePeerUdpEndpoint(peerId, family, raw16, port, punchSecret);
                } else {
                    Log.w(TAG, "Unexpected relay control message id=" + msgId);
                    break;
                }
            }
        } catch (IOException e) {
            if (mRunning) {
                Log.w(TAG, "Control TCP loop ended: " + e.getMessage());
            }
        } finally {
            boolean wasRunning = mRunning;
            stop();
            if (wasRunning && mCallback != null) {
                mCallback.onDisconnected();
            }
        }
    }

    private void handleRelayTcpOpen(int peerId, int channel) {
        int targetPort = (channel == RelayProtocol.RELAY_CHANNEL_ROOM) ? mLocalRoomPort : mLocalGamePort;
        if (targetPort <= 0) {
            sendRelayTcpClose(peerId, channel);
            return;
        }

        long key = streamKey(peerId, channel);
        Socket old = mLocalTcpSockets.remove(key);
        closeQuietly(old);

        Socket localSocket = new Socket();
        try {
            localSocket.setTcpNoDelay(true);
            localSocket.connect(new InetSocketAddress(mLoopback, targetPort), 3000);
            mLocalTcpSockets.put(key, localSocket);

            Thread reader = new Thread(() -> runLocalTcpReader(peerId, channel, key, localSocket),
                    "RelayHostLocalTcp-" + peerId + "-" + channel);
            reader.setDaemon(true);
            reader.start();
        } catch (IOException e) {
            Log.w(TAG, "Failed to open local loopback TCP to port " + targetPort + " for peer " + peerId
                    + " ch=" + channel + ": " + e.getMessage());
            closeQuietly(localSocket);
            sendRelayTcpClose(peerId, channel);
        }
    }

    private void handleRelayTcpData(int peerId, int channel, byte[] data, int length) {
        long key = streamKey(peerId, channel);
        Socket localSocket = mLocalTcpSockets.get(key);
        if (localSocket == null) {
            return;
        }
        try {
            OutputStream out = localSocket.getOutputStream();
            out.write(data, 0, length);
            out.flush();
        } catch (IOException e) {
            mLocalTcpSockets.remove(key, localSocket);
            closeQuietly(localSocket);
            sendRelayTcpClose(peerId, channel);
        }
    }

    private void handleRelayTcpClose(int peerId, int channel) {
        long key = streamKey(peerId, channel);
        Socket localSocket = mLocalTcpSockets.remove(key);
        closeQuietly(localSocket);
    }

    private void runLocalTcpReader(int peerId, int channel, long key, Socket localSocket) {
        byte[] buf = new byte[RelayProtocol.TCP_READ_CHUNK_SIZE];
        try {
            InputStream in = localSocket.getInputStream();
            while (mRunning) {
                int n = in.read(buf);
                if (n == -1) {
                    break;
                }
                if (n > 0) {
                    sendRelayTcpData(peerId, channel, buf, n);
                }
            }
        } catch (IOException ignored) {
        } finally {
            mLocalTcpSockets.remove(key, localSocket);
            closeQuietly(localSocket);
            if (mRunning) {
                sendRelayTcpClose(peerId, channel);
            }
        }
    }

    private PeerUdpState getOrCreatePeerUdpState(int peerId) {
        PeerUdpState existing = mPeerUdpStates.get(peerId);
        if (existing != null) {
            return existing;
        }
        PeerUdpState created = new PeerUdpState(peerId);
        PeerUdpState raced = mPeerUdpStates.putIfAbsent(peerId, created);
        return raced != null ? raced : created;
    }

    private void handlePeerUdpEndpoint(int peerId, int family, byte[] raw16, int port, int punchSecret) {
        if (peerId == 0 || port <= 0 || port > 65535) {
            return;
        }
        InetAddress addr = RelayProtocol.parseEndpointAddress(family, raw16);
        if (addr == null) {
            return;
        }

        PeerUdpState peer = getOrCreatePeerUdpState(peerId);
        peer.punchSecret = punchSecret;
        peer.directAddress = new InetSocketAddress(addr, port);
        peer.punchAttempts = 0;
        peer.punchUnreachable = false;
        Log.i(TAG, "Received UDP endpoint for peer " + peerId + ": " + addr.getHostAddress() + ":" + port);

        // Immediately send first punch packet
        sendPunchPacket(peer, RelayProtocol.UDP_TYPE_PUNCH_PING);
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

    private void sendPunchPacket(PeerUdpState peer, byte type) {
        SocketAddress target = peer.directAddress;
        int secret = peer.punchSecret;
        if (target == null || secret == 0 || !mRunning || peer.punchUnreachable) {
            return;
        }
        DatagramSocket sock = mExternalUdpSocket;
        if (sock == null || sock.isClosed()) {
            return;
        }
        byte[] pkt = RelayProtocol.buildUdpPacket(type, mRoomId, peer.peerId, secret, null, 0, 0);
        synchronized (mExternalUdpSendLock) {
            try {
                sock.send(new DatagramPacket(pkt, pkt.length, target));
                peer.lastPunchSentMs = System.currentTimeMillis();
            } catch (IOException e) {
                // Likely cross-family unreachable (e.g. IPv4-only host trying IPv6 peer); stay on relay
                peer.punchUnreachable = true;
            }
        }
    }

    private void forwardUdpPayloadToLocalGameServer(int peerId, byte[] data, int offset, int length) {
        if (mLocalGamePort <= 0 || length <= 0) {
            return;
        }
        PeerUdpState peer = getOrCreatePeerUdpState(peerId);
        DatagramSocket localSock;
        synchronized (peer) {
            if (peer.localLoopbackSocket == null || peer.localLoopbackSocket.isClosed()) {
                try {
                    peer.localLoopbackSocket = new DatagramSocket(0, mLoopback);
                    final DatagramSocket sockRef = peer.localLoopbackSocket;
                    peer.localReaderThread = new Thread(() -> runLocalGameUdpReader(peer, sockRef),
                            "RelayHostLocalUdp-" + peerId);
                    peer.localReaderThread.setDaemon(true);
                    peer.localReaderThread.start();
                } catch (IOException e) {
                    Log.w(TAG, "Failed to open local UDP socket for peer " + peerId + ": " + e.getMessage());
                    return;
                }
            }
            localSock = peer.localLoopbackSocket;
        }

        try {
            localSock.send(new DatagramPacket(data, offset, length, mLoopback, mLocalGamePort));
        } catch (IOException ignored) {
        }
    }

    private void runLocalGameUdpReader(PeerUdpState peer, DatagramSocket localSock) {
        byte[] buf = new byte[RelayProtocol.MAX_UDP_PACKET_SIZE];
        DatagramPacket pkt = new DatagramPacket(buf, buf.length);

        while (mRunning && !localSock.isClosed()) {
            try {
                pkt.setLength(buf.length);
                localSock.receive(pkt);
                int len = pkt.getLength();
                if (len <= 0) {
                    continue;
                }

                long now = System.currentTimeMillis();
                SocketAddress directTarget = peer.directAddress;
                int punchSecret = peer.punchSecret;

                if (peer.useDirect && directTarget != null && punchSecret != 0
                        && (now - peer.lastDirectRxMs) < RelayProtocol.UDP_DIRECT_STALE_TIMEOUT_MS) {
                    byte[] directPkt = RelayProtocol.buildUdpPacket(
                            RelayProtocol.UDP_TYPE_DIRECT_DATA, mRoomId, peer.peerId, punchSecret, buf, 0, len);
                    sendExternalUdp(directPkt, directTarget);
                } else {
                    byte[] relayPkt = RelayProtocol.buildUdpPacket(
                            RelayProtocol.UDP_TYPE_RELAY_DATA, mRoomId, peer.peerId, mHostToken, buf, 0, len);
                    sendExternalUdp(relayPkt, mServerUdpAddr);
                }
            } catch (IOException e) {
                if (mRunning && !localSock.isClosed()) {
                    Log.w(TAG, "Local UDP reader error for peer " + peer.peerId + ": " + e.getMessage());
                }
                break;
            }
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

                if (roomId != mRoomId || peerId == 0) {
                    continue;
                }

                if (type == RelayProtocol.UDP_TYPE_RELAY_DATA) {
                    if (token != mHostToken) {
                        continue;
                    }
                    int payloadLen = len - RelayProtocol.UDP_HEADER_SIZE;
                    forwardUdpPayloadToLocalGameServer(peerId, buf, RelayProtocol.UDP_HEADER_SIZE, payloadLen);
                } else if (type == RelayProtocol.UDP_TYPE_PUNCH_PING
                        || type == RelayProtocol.UDP_TYPE_PUNCH_ACK
                        || type == RelayProtocol.UDP_TYPE_DIRECT_DATA) {
                    PeerUdpState peer = mPeerUdpStates.get(peerId);
                    if (peer == null || peer.punchSecret == 0 || token != peer.punchSecret) {
                        continue;
                    }

                    peer.directAddress = pkt.getSocketAddress();
                    peer.lastDirectRxMs = System.currentTimeMillis();

                    if (type == RelayProtocol.UDP_TYPE_PUNCH_PING) {
                        peer.directPingRx = true;
                        sendPunchPacket(peer, RelayProtocol.UDP_TYPE_PUNCH_ACK);
                        if (peer.directAckRx && !peer.useDirect) {
                            peer.useDirect = true;
                            Log.i(TAG, "Upgraded peer " + peerId + " UDP to direct P2P: " + peer.directAddress);
                        }
                    } else if (type == RelayProtocol.UDP_TYPE_PUNCH_ACK) {
                        peer.directAckRx = true;
                        if (!peer.useDirect) {
                            peer.useDirect = true;
                            Log.i(TAG, "Upgraded peer " + peerId + " UDP to direct P2P: " + peer.directAddress);
                        }
                    } else {
                        if (!peer.useDirect) {
                            peer.useDirect = true;
                            Log.i(TAG, "Upgraded peer " + peerId + " UDP to direct P2P (data): " + peer.directAddress);
                        }
                        int payloadLen = len - RelayProtocol.UDP_HEADER_SIZE;
                        forwardUdpPayloadToLocalGameServer(peerId, buf, RelayProtocol.UDP_HEADER_SIZE, payloadLen);
                    }
                }
            } catch (IOException e) {
                if (mRunning) {
                    Log.w(TAG, "External UDP read loop ended: " + e.getMessage());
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
                        RelayProtocol.UDP_TYPE_REGISTER, mRoomId, 0, mHostToken, null, 0, 0);
                sendExternalUdp(reg, mServerUdpAddr);
                lastRegSentMs = now;
                ++fastRegCount;
            }

            for (PeerUdpState peer : mPeerUdpStates.values()) {
                if (peer.directAddress == null || peer.punchSecret == 0 || peer.punchUnreachable) {
                    continue;
                }
                if (peer.useDirect) {
                    if (now - peer.lastDirectRxMs >= RelayProtocol.UDP_DIRECT_STALE_TIMEOUT_MS) {
                        peer.useDirect = false;
                        peer.punchAttempts = 0;
                        Log.w(TAG, "Direct P2P UDP stalled for peer " + peer.peerId + ", falling back to relay");
                    } else if (now - peer.lastPunchSentMs >= RelayProtocol.UDP_DIRECT_KEEPALIVE_MS) {
                        sendPunchPacket(peer, RelayProtocol.UDP_TYPE_PUNCH_PING);
                    }
                } else if (peer.punchAttempts < RelayProtocol.UDP_MAX_PUNCH_ATTEMPTS
                        && (now - peer.lastPunchSentMs) >= RelayProtocol.UDP_PUNCH_INTERVAL_MS) {
                    peer.punchAttempts++;
                    sendPunchPacket(peer, RelayProtocol.UDP_TYPE_PUNCH_PING);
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
}
