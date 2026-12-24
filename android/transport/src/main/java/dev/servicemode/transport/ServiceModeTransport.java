package dev.servicemode.transport;

import java.io.IOException;

/**
 * Unified transport boundary for AOSP Samsung ServiceMode.
 * Implementation: ModuleSocketTransport (/dev/servicemode_bridge/sock).
 */
public interface ServiceModeTransport {
    final class ProbeResult {
        public final boolean reachable;
        public final String backend;
        public final String chipset;
        public final String hal;
        public final String summary;
        public final String rawJson;

        public ProbeResult(boolean reachable, String backend, String chipset,
                           String hal, String summary, String rawJson) {
            this.reachable = reachable;
            this.backend = backend;
            this.chipset = chipset;
            this.hal = hal;
            this.summary = summary;
            this.rawJson = rawJson;
        }
    }

    interface UnsolicitedListener {
        void onIndication(int slot, byte[] payload);
    }

    String name();
    ProbeResult probe();
    byte[] openSession(int slot) throws IOException;
    default byte[] openSession(int slot, int modeType, int subType) throws IOException {
        return openSession(slot);
    }
    byte[] sendRaw(int slot, byte[] frame) throws IOException;
    void closeSession(int slot);
    default void closeSessionLocal(int slot) { closeSession(slot); }
    default void disconnect() {}
    default void setUnsolicitedListener(UnsolicitedListener listener) {}
    default void drainIndications() {}
}
