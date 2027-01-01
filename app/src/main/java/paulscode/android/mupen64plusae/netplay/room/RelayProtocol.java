package paulscode.android.mupen64plusae.netplay.room;

import java.io.IOException;
import java.io.InputStream;
import java.net.InetAddress;
import java.net.UnknownHostException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/**
 * Wire protocol constants and helpers shared by OnlineNetplayHandler,
 * RelayHostBridge, and RelayClientBridge, matching np-room-manager's RelayProtocol.hpp.
 */
public final class RelayProtocol {

    private RelayProtocol() {}

    // TCP message IDs
    static final int MSG_INIT_SESSION = 0;
    static final int MSG_REGISTER_NP_SERVER = 1;
    static final int MSG_NP_SERVER_GAME_STARTED = 2;
    static final int MSG_NP_CLIENT_REQUEST_REGISTRATION = 3;
    static final int MSG_REGISTER_NP_SERVER_RELAY = 4;
    static final int MSG_NP_CLIENT_REQUEST_REGISTRATION_V2 = 5;
    static final int MSG_RELAY_TCP_OPEN = 6;
    static final int MSG_RELAY_TCP_DATA = 7;
    static final int MSG_RELAY_TCP_CLOSE = 8;

    static final int MSG_INIT_SESSION_RESPONSE = 100;
    static final int MSG_REGISTER_NP_SERVER_RESPONSE = 101;
    static final int MSG_NP_CLIENT_REQUEST_REGISTRATION_RESPONSE = 103;
    static final int MSG_REGISTER_NP_SERVER_RELAY_RESPONSE = 104;
    static final int MSG_NP_CLIENT_REQUEST_REGISTRATION_V2_RESPONSE = 105;
    static final int MSG_RELAY_PEER_UDP_ENDPOINT = 106;

    // Room V2 modes
    static final int ROOM_MODE_NOT_FOUND = 0;
    static final int ROOM_MODE_DIRECT = 1;
    static final int ROOM_MODE_RELAY = 2;

    // Logical multiplexed TCP channels
    static final int RELAY_CHANNEL_ROOM = 0;
    static final int RELAY_CHANNEL_GAME_TCP = 1;

    // Limits
    static final int MAX_RELAY_TCP_PAYLOAD = 16384;
    static final int TCP_READ_CHUNK_SIZE = 8192;
    static final int MAX_UDP_PACKET_SIZE = 2048;

    // UDP magic ("M6RP") and packet types
    static final byte[] UDP_MAGIC = new byte[] { 'M', '6', 'R', 'P' };
    static final int UDP_HEADER_SIZE = 17; // 4B magic + 1B type + 4B roomId + 4B peerId + 4B token
    static final int UDP_REGISTER_ACK_SIZE = 9;

    static final byte UDP_TYPE_REGISTER = 1;
    static final byte UDP_TYPE_REGISTER_ACK = 2;
    static final byte UDP_TYPE_RELAY_DATA = 3;
    static final byte UDP_TYPE_PUNCH_PING = 4;
    static final byte UDP_TYPE_PUNCH_ACK = 5;
    static final byte UDP_TYPE_DIRECT_DATA = 6;

    // Hole punching & keepalive timings
    static final long UDP_REGISTER_INTERVAL_MS = 5000;
    static final long UDP_PUNCH_INTERVAL_MS = 200;
    static final int UDP_MAX_PUNCH_ATTEMPTS = 30;
    static final long UDP_DIRECT_KEEPALIVE_MS = 2500;
    static final long UDP_DIRECT_STALE_TIMEOUT_MS = 7000;

    static boolean readFully(InputStream in, byte[] buf, int offset, int length) throws IOException {
        int total = 0;
        while (total < length) {
            int r = in.read(buf, offset + total, length - total);
            if (r == -1) {
                return false;
            }
            total += r;
        }
        return true;
    }

    static byte[] buildUdpPacket(byte type, int roomId, int peerId, int token,
                                 byte[] payload, int payloadOffset, int payloadLen) {
        byte[] packet = new byte[UDP_HEADER_SIZE + payloadLen];
        ByteBuffer bb = ByteBuffer.wrap(packet).order(ByteOrder.BIG_ENDIAN);
        bb.put(UDP_MAGIC);
        bb.put(type);
        bb.putInt(roomId);
        bb.putInt(peerId);
        bb.putInt(token);
        if (payload != null && payloadLen > 0) {
            bb.put(payload, payloadOffset, payloadLen);
        }
        return packet;
    }

    static boolean hasUdpMagic(byte[] data, int length) {
        return length >= UDP_REGISTER_ACK_SIZE
                && data[0] == UDP_MAGIC[0]
                && data[1] == UDP_MAGIC[1]
                && data[2] == UDP_MAGIC[2]
                && data[3] == UDP_MAGIC[3];
    }

    static InetAddress parseEndpointAddress(int family, byte[] raw16) {
        try {
            if (family == 4) {
                byte[] v4 = new byte[4];
                System.arraycopy(raw16, 0, v4, 0, 4);
                return InetAddress.getByAddress(v4);
            } else if (family == 6) {
                return InetAddress.getByAddress(raw16);
            }
        } catch (UnknownHostException ignored) {
        }
        return null;
    }

    static InetAddress loopbackIpv4() {
        try {
            return InetAddress.getByAddress(new byte[] { 127, 0, 0, 1 });
        } catch (UnknownHostException e) {
            throw new IllegalStateException("Unable to construct IPv4 loopback address", e);
        }
    }
}
