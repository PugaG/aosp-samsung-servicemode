package dev.servicemode.transport;

import android.net.LocalSocket;
import android.net.LocalSocketAddress;

import dev.servicemode.protocol.BridgeWireProtocol;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;

/**
 * Primary transport connecting to servicemoded over /dev/servicemode_bridge/sock.
 * Maintains a persistent LocalSocket across HELLO -> OPEN_SESSION -> SEND_RAW -> CLOSE_SESSION
 * so servicemoded preserves session ownership for the duration of the ServiceMode session.
 */
public final class ModuleSocketTransport implements ServiceModeTransport {
    public static final String SOCKET_PATH = "/dev/servicemode_bridge/sock";
    private static final int TIMEOUT_MS = 5000;
    private static final int PROBE_TIMEOUT_MS = 15000;

    private LocalSocket socket;
    private OutputStream out;
    private InputStream in;
    private volatile UnsolicitedListener unsolicitedListener;

    @Override
    public void setUnsolicitedListener(UnsolicitedListener listener) {
        this.unsolicitedListener = listener;
    }

    @Override
    public synchronized void drainIndications() {
        try {
            while (socket != null && in != null && in.available() >= BridgeWireProtocol.HEADER_BYTES) {
                BridgeWireProtocol.Frame f = BridgeWireProtocol.readFrame(in);
                if (f.type == BridgeWireProtocol.MSG_IND_EVENT) {
                    notifyIndication(f.slot & 0xFF, f.payload);
                } else {
                    closeQuietly();
                    break;
                }
            }
        } catch (IOException ignored) {
            closeQuietly();
        }
    }

    private void notifyIndication(int slot, byte[] payload) {
        UnsolicitedListener l = unsolicitedListener;
        if (l != null && payload != null && payload.length > 0) {
            l.onIndication(slot, payload);
        }
    }

    @Override
    public String name() {
        return "ModuleSocket";
    }

    @Override
    public synchronized ProbeResult probe() {
        try {
            ensureConnected();
            socket.setSoTimeout(PROBE_TIMEOUT_MS);
            out.write(BridgeWireProtocol.encode(
                    BridgeWireProtocol.MSG_HELLO_REQ, BridgeWireProtocol.SLOT_NONE, null));
            out.flush();
            BridgeWireProtocol.Frame rsp;
            while (true) {
                rsp = BridgeWireProtocol.readFrame(in);
                if (rsp.type == BridgeWireProtocol.MSG_IND_EVENT) {
                    notifyIndication(rsp.slot & 0xFF, rsp.payload);
                    continue;
                }
                break;
            }
            if (rsp.type == BridgeWireProtocol.MSG_HELLO_RSP) {
                String json = new String(rsp.payload, StandardCharsets.UTF_8);
                String chipset = extractJsonString(json, "chipset", "unknown");
                String hal = extractJsonString(json, "recommendedHal", "none").toUpperCase();
                boolean liveOk = json.contains("\"liveSupported\":true");
                String bridgeLabel = "AIDL".equals(hal) ? "ISehRadioBridge" : "ISehBridge";
                String badge = liveOk ? bridgeLabel : (json.contains("\"ownerConflict\":true") ? "Conflict" : "Probe OK");
                return new ProbeResult(true, "Module", chipset, hal, badge, json);
            }
            if (rsp.type == BridgeWireProtocol.MSG_ERROR) {
                String err = new String(BridgeWireProtocol.errorPayload(rsp), StandardCharsets.UTF_8);
                closeQuietly();
                return new ProbeResult(true, "Module", "unknown", "none", "Err: " + err, err);
            }
            closeQuietly();
            return new ProbeResult(false, "Module", "unknown", "none", "Bad reply", "");
        } catch (IOException e) {
            closeQuietly();
            return new ProbeResult(false, "Module", "unknown", "none",
                    "Socket inactive (" + e.getMessage() + ")", "");
        } finally {
            if (socket != null) {
                try { socket.setSoTimeout(TIMEOUT_MS); } catch (IOException ignored) {}
            }
        }
    }

    @Override
    public synchronized byte[] openSession(int slot) throws IOException {
        return roundTrip(BridgeWireProtocol.MSG_OPEN_SESSION, (byte) slot, null);
    }

    @Override
    public synchronized byte[] openSession(int slot, int modeType, int subType) throws IOException {
        byte[] payload = new byte[] { (byte) modeType, (byte) subType };
        return roundTrip(BridgeWireProtocol.MSG_OPEN_SESSION, (byte) slot, payload);
    }

    @Override
    public synchronized byte[] sendRaw(int slot, byte[] frame) throws IOException {
        return roundTrip(BridgeWireProtocol.MSG_SEND_RAW, (byte) slot, frame);
    }

    @Override
    public synchronized void closeSession(int slot) {
        try {
            if (socket != null) {
                roundTrip(BridgeWireProtocol.MSG_CLOSE_SESSION, (byte) slot, null);
            }
        } catch (IOException ignored) {
        } finally {
            closeQuietly();
        }
    }

    @Override
    public synchronized void closeSessionLocal(int slot) {
        try {
            if (socket != null) {
                roundTrip(BridgeWireProtocol.MSG_CLOSE_SESSION, (byte) slot, new byte[] { 1 });
            }
        } catch (IOException ignored) {
        } finally {
            closeQuietly();
        }
    }

    @Override
    public synchronized void disconnect() {
        closeQuietly();
    }

    private byte[] roundTrip(byte type, byte slot, byte[] payload) throws IOException {
        ensureConnected();
        try {
            out.write(BridgeWireProtocol.encode(type, slot, payload));
            out.flush();
            while (true) {
                BridgeWireProtocol.Frame rsp = BridgeWireProtocol.readFrame(in);
                if (rsp.type == BridgeWireProtocol.MSG_IND_EVENT) {
                    // Unsolicited indications NEVER complete a pending request.
                    notifyIndication(rsp.slot & 0xFF, rsp.payload);
                    continue;
                }
                if (rsp.type == BridgeWireProtocol.MSG_FRAME_EVENT
                        || rsp.type == BridgeWireProtocol.MSG_HELLO_RSP) {
                    return rsp.payload;
                }
                if (rsp.type == BridgeWireProtocol.MSG_ERROR) {
                    int code = BridgeWireProtocol.errorCode(rsp);
                    String msg = new String(BridgeWireProtocol.errorPayload(rsp), StandardCharsets.UTF_8);
                    throw new IOException(BridgeWireProtocol.errorName(code) + ": " + msg);
                }
                throw new IOException("Unexpected reply type: 0x" + Integer.toHexString(rsp.type & 0xFF));
            }
        } catch (IOException e) {
            String msg = e.getMessage();
            if (msg == null || !msg.startsWith("ERR_")) {
                closeQuietly();
            }
            throw e;
        }
    }

    private void ensureConnected() throws IOException {
        if (socket != null && socket.isConnected()) {
            return;
        }
        closeQuietly();
        LocalSocket sock = new LocalSocket();
        sock.connect(new LocalSocketAddress(SOCKET_PATH, LocalSocketAddress.Namespace.FILESYSTEM));
        sock.setSoTimeout(TIMEOUT_MS);
        socket = sock;
        out = sock.getOutputStream();
        in = sock.getInputStream();
    }

    private void closeQuietly() {
        if (socket != null) {
            try { socket.close(); } catch (IOException ignored) {}
        }
        socket = null;
        out = null;
        in = null;
    }

    private static String extractJsonString(String json, String key, String fallback) {
        String needle = "\"" + key + "\":\"";
        int idx = json.indexOf(needle);
        if (idx < 0) return fallback;
        int start = idx + needle.length();
        int end = json.indexOf('"', start);
        return end > start ? json.substring(start, end) : fallback;
    }
}
