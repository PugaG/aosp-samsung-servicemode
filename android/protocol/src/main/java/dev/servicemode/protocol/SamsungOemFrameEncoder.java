package dev.servicemode.protocol;

/**
 * Verbatim Java port of reference/include/SamsungOemFrameEncoder.h.
 * Verified A52s Samsung ServiceMode OEM raw framing:
 *   ENTER:         {0x01, 0x01, 0x00, 0x08, 0x04, 0x01, 0x23, 0x00}
 *   EXIT:          {0x01, 0x02, 0x00, 0x06, 0x04, 0x01}
 *   KEY:           {0x01, 0x03, 0x00, 0x07, 0x04, keyChar, 0x00}
 *   CACHED_SCREEN: {0x01, 0x03, 0x00, 0x07, 0x04, 0x00, 0x01}
 */
public final class SamsungOemFrameEncoder {
    public static final int VERIFIED_SERVICE_MODE_TYPE = 0x04;
    public static final int VERIFIED_SERVICE_MODE_SUB_TYPE = 0x01;
    public static final int BASIC_INFO_MODE_TYPE = 0x04;
    public static final int BASIC_INFO_SUB_TYPE = 0x04;

    private SamsungOemFrameEncoder() {}

    public static boolean isSupportedModeType(int modeType) {
        return modeType == VERIFIED_SERVICE_MODE_TYPE || modeType == BASIC_INFO_MODE_TYPE;
    }

    public static boolean isSupportedMode(int modeType, int subType) {
        return (modeType == VERIFIED_SERVICE_MODE_TYPE && subType == VERIFIED_SERVICE_MODE_SUB_TYPE)
                || (modeType == BASIC_INFO_MODE_TYPE && subType == BASIC_INFO_SUB_TYPE);
    }

    public static boolean isAllowedKey(int keyCode) {
        return (keyCode >= '0' && keyCode <= '9')
                || (keyCode >= 'A' && keyCode <= 'Z')
                || keyCode == '*'
                || keyCode == '#'
                || keyCode == '\\'
                || keyCode == '-';
    }

    public static byte[] encodeOpen() {
        return encodeOpen(VERIFIED_SERVICE_MODE_TYPE, VERIFIED_SERVICE_MODE_SUB_TYPE);
    }

    public static byte[] encodeOpen(int modeType, int subType) {
        if (!isSupportedMode(modeType, subType)) {
            throw new IllegalArgumentException("Unsupported modeType/subType");
        }
        byte param = (subType == BASIC_INFO_SUB_TYPE) ? (byte) 0x00 : (byte) 0x23;
        return new byte[] {
            0x01, 0x01, 0x00, 0x08,
            (byte) modeType, (byte) subType, param, 0x00
        };
    }

    public static byte[] encodeRefresh() {
        return encodeRefresh(VERIFIED_SERVICE_MODE_TYPE);
    }

    public static byte[] encodeRefresh(int modeType) {
        if (!isSupportedModeType(modeType)) {
            throw new IllegalArgumentException("Unsupported modeType");
        }
        return new byte[] {
            0x01, 0x03, 0x00, 0x07,
            (byte) modeType, 0x00, 0x01
        };
    }

    public static byte[] encodeKey(int keyCode) {
        return encodeKey(VERIFIED_SERVICE_MODE_TYPE, keyCode);
    }

    public static byte[] encodeKey(int modeType, int keyCode) {
        if (!isSupportedModeType(modeType) || !isAllowedKey(keyCode)) {
            throw new IllegalArgumentException("Disallowed keyCode: " + keyCode);
        }
        return new byte[] {
            0x01, 0x03, 0x00, 0x07,
            (byte) modeType, (byte) keyCode, 0x00
        };
    }

    public static byte[] encodeClose() {
        return encodeClose(VERIFIED_SERVICE_MODE_TYPE, VERIFIED_SERVICE_MODE_SUB_TYPE);
    }

    public static byte[] encodeClose(int modeType, int subType) {
        if (!isSupportedMode(modeType, subType)) {
            throw new IllegalArgumentException("Unsupported modeType/subType");
        }
        return new byte[] {
            0x01, 0x02, 0x00, 0x06,
            (byte) modeType, (byte) subType
        };
    }
}
