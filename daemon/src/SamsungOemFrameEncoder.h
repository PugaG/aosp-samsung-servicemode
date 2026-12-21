#pragma once

#include <cstdint>
#include <vector>

namespace smd {

// Verified Samsung ServiceMode OEM raw framing (matches BridgeMain.java & reference header):
// - ENTER:         {0x01, 0x01, 0x00, 0x08, 0x04, 0x01, 0x23, 0x00}
// - EXIT:          {0x01, 0x02, 0x00, 0x06, 0x04, 0x01}
// - KEY:           {0x01, 0x03, 0x00, 0x07, 0x04, keyChar, 0x00}
// - CACHED_SCREEN: {0x01, 0x03, 0x00, 0x07, 0x04, 0x00, 0x01}
inline constexpr int32_t kVerifiedServiceModeType = 0x04;
inline constexpr int32_t kVerifiedServiceModeSubType = 0x01;

class ISehFrameEncoder {
public:
    virtual ~ISehFrameEncoder() = default;
    virtual bool encodeOpen(int32_t modeType, int32_t subType, std::vector<uint8_t>* out) const = 0;
    virtual bool encodeRefresh(int32_t modeType, std::vector<uint8_t>* out) const = 0;
    virtual bool encodeKey(int32_t modeType, int32_t keyCode, std::vector<uint8_t>* out) const = 0;
    virtual bool encodeClose(int32_t modeType, int32_t subType, std::vector<uint8_t>* out) const = 0;
};

class SamsungOemFrameEncoder final : public ISehFrameEncoder {
public:
    static bool isAllowedKey(int32_t keyCode) {
        return (keyCode >= '0' && keyCode <= '9') ||
               (keyCode >= 'A' && keyCode <= 'Z') ||
               keyCode == '*' || keyCode == '#' ||
               keyCode == '\\' || keyCode == '-';
    }

    bool encodeOpen(int32_t modeType, int32_t subType, std::vector<uint8_t>* out) const override {
        if (!out || modeType != kVerifiedServiceModeType || subType != kVerifiedServiceModeSubType) {
            return false;
        }
        *out = {0x01, 0x01, 0x00, 0x08,
                static_cast<uint8_t>(modeType),
                static_cast<uint8_t>(subType),
                0x23, 0x00};
        return true;
    }

    bool encodeRefresh(int32_t modeType, std::vector<uint8_t>* out) const override {
        if (!out || modeType != kVerifiedServiceModeType) return false;
        *out = {0x01, 0x03, 0x00, 0x07,
                static_cast<uint8_t>(modeType),
                0x00, 0x01};
        return true;
    }

    bool encodeKey(int32_t modeType, int32_t keyCode, std::vector<uint8_t>* out) const override {
        if (!out || modeType != kVerifiedServiceModeType || !isAllowedKey(keyCode)) {
            return false;
        }
        *out = {0x01, 0x03, 0x00, 0x07,
                static_cast<uint8_t>(modeType),
                static_cast<uint8_t>(keyCode),
                0x00};
        return true;
    }

    bool encodeClose(int32_t modeType, int32_t subType, std::vector<uint8_t>* out) const override {
        if (!out || modeType != kVerifiedServiceModeType || subType != kVerifiedServiceModeSubType) {
            return false;
        }
        *out = {0x01, 0x02, 0x00, 0x06,
                static_cast<uint8_t>(modeType),
                static_cast<uint8_t>(subType)};
        return true;
    }
};

}  // namespace smd
