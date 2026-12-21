#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace smd {

inline constexpr uint8_t kMagic = 0x53;   // 'S'
inline constexpr uint8_t kVersion = 0x01;
inline constexpr uint8_t kSlotNone = 0xFF;
inline constexpr uint32_t kMaxPayloadBytes = 65536;
inline constexpr size_t kHeaderBytes = 8;

enum class MsgType : uint8_t {
    HELLO_REQ     = 0x01,
    OPEN_SESSION  = 0x02,
    SEND_RAW      = 0x03,
    CLOSE_SESSION = 0x04,
    PING          = 0x05,
    HELLO_RSP     = 0x81,
    FRAME_EVENT   = 0x83,
    IND_EVENT     = 0x84,
    PONG          = 0x85,
    ERROR         = 0xFF,
};

enum class ErrCode : uint8_t {
    BAD_FRAME       = 0x01,
    AUTH_DENIED     = 0x02,
    BUSY            = 0x03,
    NOT_IMPLEMENTED = 0x04,
    OWNER_CONFLICT  = 0x05,
    TIMEOUT         = 0x06,
    INTERNAL        = 0x07,
};

struct Frame {
    uint8_t magic = kMagic;
    uint8_t version = kVersion;
    MsgType type = MsgType::ERROR;
    uint8_t slot = kSlotNone;
    std::vector<uint8_t> payload;
};

inline void writeLe32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

inline uint32_t readLe32(const uint8_t* src) {
    return static_cast<uint32_t>(src[0]) |
           (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) |
           (static_cast<uint32_t>(src[3]) << 24);
}

inline std::vector<uint8_t> encodeFrame(MsgType type, uint8_t slot,
                                        const uint8_t* data, size_t len) {
    std::vector<uint8_t> out(kHeaderBytes + len);
    out[0] = kMagic;
    out[1] = kVersion;
    out[2] = static_cast<uint8_t>(type);
    out[3] = slot;
    writeLe32(out.data() + 4, static_cast<uint32_t>(len));
    if (len > 0 && data != nullptr) {
        std::memcpy(out.data() + kHeaderBytes, data, len);
    }
    return out;
}

inline std::vector<uint8_t> encodeJsonFrame(MsgType type, uint8_t slot,
                                            const std::string& json) {
    return encodeFrame(type, slot,
                       reinterpret_cast<const uint8_t*>(json.data()),
                       json.size());
}

inline std::vector<uint8_t> encodeErrorFrame(ErrCode code, uint8_t slot,
                                             const std::string& msg) {
    std::vector<uint8_t> payload;
    payload.reserve(1 + msg.size());
    payload.push_back(static_cast<uint8_t>(code));
    payload.insert(payload.end(), msg.begin(), msg.end());
    return encodeFrame(MsgType::ERROR, slot, payload.data(), payload.size());
}

}  // namespace smd
