package dev.servicemode.protocol;

import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.util.Arrays;

/**
 * 8-byte little-endian binary wire protocol matching daemon/src/Protocol.h.
 */
public final class BridgeWireProtocol {
    public static final byte MAGIC = 0x53; // 'S'
    public static final byte VERSION = 0x01;
    public static final byte SLOT_NONE = (byte) 0xFF;
    public static final int HEADER_BYTES = 8;
    public static final int MAX_PAYLOAD_BYTES = 65536;

    public static final byte MSG_HELLO_REQ = 0x01;
    public static final byte MSG_OPEN_SESSION = 0x02;
    public static final byte MSG_SEND_RAW = 0x03;
    public static final byte MSG_CLOSE_SESSION = 0x04;
    public static final byte MSG_PING = 0x05;
    public static final byte MSG_HELLO_RSP = (byte) 0x81;
    public static final byte MSG_FRAME_EVENT = (byte) 0x83;
    public static final byte MSG_IND_EVENT = (byte) 0x84;
    public static final byte MSG_PONG = (byte) 0x85;
    public static final byte MSG_ERROR = (byte) 0xFF;

    public static final byte ERR_BAD_FRAME = 0x01;
    public static final byte ERR_AUTH_DENIED = 0x02;
    public static final byte ERR_BUSY = 0x03;
    public static final byte ERR_NOT_IMPLEMENTED = 0x04;
    public static final byte ERR_OWNER_CONFLICT = 0x05;
    public static final byte ERR_TIMEOUT = 0x06;
    public static final byte ERR_INTERNAL = 0x07;

    public static final class Frame {
        public final byte type;
        public final byte slot;
        public final byte[] payload;

        public Frame(byte type, byte slot, byte[] payload) {
            this.type = type;
            this.slot = slot;
            this.payload = payload == null ? new byte[0] : payload;
        }
    }

    private BridgeWireProtocol() {}

    public static byte[] encode(byte type, byte slot, byte[] payload) {
        byte[] data = payload == null ? new byte[0] : payload;
        if (data.length > MAX_PAYLOAD_BYTES) {
            throw new IllegalArgumentException("Payload exceeds max: " + data.length);
        }
        byte[] out = new byte[HEADER_BYTES + data.length];
        out[0] = MAGIC;
        out[1] = VERSION;
        out[2] = type;
        out[3] = slot;
        int len = data.length;
        out[4] = (byte) (len & 0xFF);
        out[5] = (byte) ((len >>> 8) & 0xFF);
        out[6] = (byte) ((len >>> 16) & 0xFF);
        out[7] = (byte) ((len >>> 24) & 0xFF);
        if (len > 0) {
            System.arraycopy(data, 0, out, HEADER_BYTES, len);
        }
        return out;
    }

    public static Frame readFrame(InputStream in) throws IOException {
        byte[] hdr = readExact(in, HEADER_BYTES);
        if (hdr[0] != MAGIC || hdr[1] != VERSION) {
            throw new IOException("Invalid bridge header magic/version");
        }
        int len = (hdr[4] & 0xFF)
                | ((hdr[5] & 0xFF) << 8)
                | ((hdr[6] & 0xFF) << 16)
                | ((hdr[7] & 0xFF) << 24);
        if (len < 0 || len > MAX_PAYLOAD_BYTES) {
            throw new IOException("Invalid payload length: " + len);
        }
        byte[] payload = len == 0 ? new byte[0] : readExact(in, len);
        return new Frame(hdr[2], hdr[3], payload);
    }

    private static byte[] readExact(InputStream in, int n) throws IOException {
        byte[] buf = new byte[n];
        int got = 0;
        while (got < n) {
            int r = in.read(buf, got, n - got);
            if (r < 0) throw new EOFException("Unexpected EOF");
            got += r;
        }
        return buf;
    }

    public static int errorCode(Frame frame) {
        if (frame == null || frame.payload.length == 0) return 0;
        return frame.payload[0] & 0xFF;
    }

    public static String errorName(int code) {
        switch (code) {
            case ERR_BAD_FRAME: return "ERR_BAD_FRAME";
            case ERR_AUTH_DENIED: return "ERR_AUTH_DENIED";
            case ERR_BUSY: return "ERR_BUSY";
            case ERR_NOT_IMPLEMENTED: return "ERR_NOT_IMPLEMENTED";
            case ERR_OWNER_CONFLICT: return "ERR_OWNER_CONFLICT";
            case ERR_TIMEOUT: return "ERR_TIMEOUT";
            case ERR_INTERNAL: return "ERR_INTERNAL";
            default: return "ERR_0x" + Integer.toHexString(code);
        }
    }

    public static byte[] errorPayload(Frame frame) {
        if (frame.payload.length <= 1) return new byte[0];
        return Arrays.copyOfRange(frame.payload, 1, frame.payload.length);
    }
}
