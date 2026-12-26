#pragma once

#include "EngineeringSessionCore.h"
#include "SamsungOemFrameEncoder.h"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace smd {

inline constexpr int32_t kFirstEngineeringSerial = 0x6B00;
inline constexpr size_t kMaxRawResponsePayload = 8192;
inline constexpr auto kDefaultRawTimeout = std::chrono::milliseconds(3500);

// Reserved fixed serials used by sehradiomanager initialization.
inline constexpr int32_t kReservedManagerSerial1 = 0x3232;
inline constexpr int32_t kReservedManagerSerial2 = 0x3233;
inline constexpr int32_t kReservedManagerSerial3 = 0x4242;

inline constexpr int32_t kTransportErrInvalidFrame = -1001;
inline constexpr int32_t kTransportErrLocalRejected = -1002;
inline constexpr int32_t kTransportErrSubmitFailed = -1003;
inline constexpr int32_t kTransportErrTimeout = -1004;
inline constexpr int32_t kTransportErrRadioDied = -1005;
inline constexpr int32_t kTransportErrOversizedPayload = -1006;
inline constexpr int32_t kTransportErrConcurrentPending = -1007;

enum class RawResponseType : int32_t {
    SOLICITED = 0,
    SOLICITED_ACK = 1,
    SOLICITED_ACK_EXP = 2,
};

enum class RawSubmitStatus : int32_t {
    SUBMITTED = 0,
    LOCAL_REJECTED = 1,
    TRANSPORT_ERROR = 2,
};

class ISehRawSubmitter {
public:
    virtual ~ISehRawSubmitter() = default;
    virtual RawSubmitStatus submitRaw(int32_t slotIndex,
                                      int32_t serial,
                                      const std::vector<uint8_t>& frame) = 0;
};

class OemRawTransport final : public IRawServiceModeTransport {
public:
    OemRawTransport(ISehRawSubmitter& submitter,
                    const ISehFrameEncoder& encoder,
                    std::chrono::milliseconds timeout = kDefaultRawTimeout,
                    uint64_t initialGeneration = 1)
        : submitter_(submitter),
          encoder_(encoder),
          timeout_(timeout),
          activeGeneration_(initialGeneration) {}

    bool advanceRadioGeneration(uint64_t newGeneration) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (newGeneration == 0 || newGeneration <= activeGeneration_) return false;
        activeGeneration_ = newGeneration;
        radioDied_ = false;
        pending_ = PendingCall{};
        cv_.notify_all();
        return true;
    }

    TransportResponse openSession(int32_t slotIndex, int32_t modeType, int32_t subType) override {
        std::vector<uint8_t> frame;
        if (!encoder_.encodeOpen(modeType, subType, &frame) || frame.empty()) {
            return {TransportStatus::LOCAL_REJECTED, kTransportErrInvalidFrame, {}};
        }
        return transact(slotIndex, frame);
    }

    TransportResponse refreshScreen(int32_t slotIndex, int32_t modeType) override {
        std::vector<uint8_t> frame;
        if (!encoder_.encodeRefresh(modeType, &frame) || frame.empty()) {
            return {TransportStatus::LOCAL_REJECTED, kTransportErrInvalidFrame, {}};
        }
        return transact(slotIndex, frame);
    }

    TransportResponse sendKey(int32_t slotIndex, int32_t modeType, int32_t keyCode) override {
        std::vector<uint8_t> frame;
        if (!encoder_.encodeKey(modeType, keyCode, &frame) || frame.empty()) {
            return {TransportStatus::LOCAL_REJECTED, kTransportErrInvalidFrame, {}};
        }
        return transact(slotIndex, frame);
    }

    TransportResponse sendString(int32_t slotIndex, int32_t modeType, const std::string& input) override {
        if (input.empty() || input.size() > kMaxStringInputLen) {
            return {TransportStatus::LOCAL_REJECTED, kTransportErrInvalidFrame, {}};
        }
        std::vector<std::vector<uint8_t>> frames;
        frames.reserve(input.size());
        for (char c : input) {
            std::vector<uint8_t> f;
            if (!encoder_.encodeKey(modeType, static_cast<unsigned char>(c), &f) || f.empty()) {
                return {TransportStatus::LOCAL_REJECTED, kTransportErrInvalidFrame, {}};
            }
            frames.push_back(std::move(f));
        }

        TransportResponse last{TransportStatus::OK, 0, {}};
        for (size_t idx = 0; idx < frames.size(); ++idx) {
            last = transact(slotIndex, frames[idx]);
            if (last.status != TransportStatus::OK) {
                if (idx > 0 && last.status == TransportStatus::LOCAL_REJECTED) {
                    last.status = TransportStatus::FAILED;
                }
                return last;
            }
        }
        return last;
    }

    TransportResponse sendRawFrame(int32_t slotIndex, const std::vector<uint8_t>& frame) override {
        if (frame.empty() || frame.size() > kMaxRawResponsePayload) {
            return {TransportStatus::LOCAL_REJECTED, kTransportErrInvalidFrame, {}};
        }
        return transact(slotIndex, frame);
    }

    TransportResponse closeSession(int32_t slotIndex, int32_t modeType, int32_t subType) override {
        std::vector<uint8_t> frame;
        if (!encoder_.encodeClose(modeType, subType, &frame) || frame.empty()) {
            return {TransportStatus::LOCAL_REJECTED, kTransportErrInvalidFrame, {}};
        }
        return transact(slotIndex, frame);
    }

    void sendExitBestEffort(int32_t slotIndex, int32_t modeType, int32_t subType) override {
        std::vector<uint8_t> frame;
        if (!encoder_.encodeClose(modeType, subType, &frame) || frame.empty()) {
            return;
        }
        int32_t serial = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (radioDied_) return;
            serial = allocateSerialLocked();
        }
        (void)submitter_.submitRaw(slotIndex, serial, frame);
    }

    bool onHidlRawResponse(uint64_t generation,
                           int32_t slotIndex,
                           RawResponseType type,
                           int32_t serial,
                           int32_t radioError,
                           const int8_t* data,
                           size_t length) {
        if ((type != RawResponseType::SOLICITED && type != RawResponseType::SOLICITED_ACK_EXP)
                || serial <= 0) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation == 0 || generation != activeGeneration_) return false;
        if (!pending_.active || pending_.completed) return false;
        if (pending_.slotIndex != slotIndex || pending_.serial != serial) return false;

        pending_.completed = true;
        pending_.radioError = radioError;
        if (length > kMaxRawResponsePayload) {
            pending_.oversized = true;
            pending_.payload.clear();
        } else {
            pending_.oversized = false;
            if (length > 0 && data != nullptr) {
                const uint8_t* u8 = reinterpret_cast<const uint8_t*>(data);
                pending_.payload.assign(u8, u8 + length);
            } else {
                pending_.payload.clear();
            }
        }
        cv_.notify_one();
        return true;
    }

    bool onRawResponse(uint64_t generation,
                       int32_t slotIndex,
                       RawResponseType type,
                       int32_t serial,
                       int32_t radioError,
                       const std::vector<uint8_t>& data,
                       bool forceOversized = false) {
        if ((type != RawResponseType::SOLICITED && type != RawResponseType::SOLICITED_ACK_EXP)
                || serial <= 0) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation == 0 || generation != activeGeneration_) return false;
        if (!pending_.active || pending_.completed) return false;
        if (pending_.slotIndex != slotIndex || pending_.serial != serial) return false;

        pending_.completed = true;
        pending_.radioError = radioError;
        if (forceOversized || data.size() > kMaxRawResponsePayload) {
            pending_.oversized = true;
            pending_.payload.clear();
        } else {
            pending_.oversized = false;
            pending_.payload = data;
        }
        cv_.notify_one();
        return true;
    }

    void onRadioDied() {
        std::lock_guard<std::mutex> lock(mutex_);
        radioDied_ = true;
        cv_.notify_all();
    }

    static bool isReservedSerial(int32_t serial) {
        return serial <= 0 ||
               serial == kReservedManagerSerial1 ||
               serial == kReservedManagerSerial2 ||
               serial == kReservedManagerSerial3;
    }

private:
    struct PendingCall {
        bool active = false;
        bool completed = false;
        bool oversized = false;
        int32_t slotIndex = -1;
        int32_t serial = 0;
        int32_t radioError = 0;
        std::vector<uint8_t> payload;
    };

    int32_t allocateSerialLocked() {
        while (true) {
            const int32_t candidate = nextSerial_;
            if (nextSerial_ >= std::numeric_limits<int32_t>::max() - 1) {
                nextSerial_ = 1;
            } else {
                ++nextSerial_;
            }
            if (!isReservedSerial(candidate)) return candidate;
        }
    }

    TransportResponse transact(int32_t slotIndex, const std::vector<uint8_t>& frame) {
        int32_t serial = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (radioDied_) {
                return {TransportStatus::LOCAL_REJECTED, kTransportErrRadioDied, {}};
            }
            if (pending_.active) {
                return {TransportStatus::LOCAL_REJECTED, kTransportErrConcurrentPending, {}};
            }
            serial = allocateSerialLocked();
            pending_ = PendingCall{};
            pending_.active = true;
            pending_.slotIndex = slotIndex;
            pending_.serial = serial;
        }

        const RawSubmitStatus sub = submitter_.submitRaw(slotIndex, serial, frame);

        std::unique_lock<std::mutex> lock(mutex_);
        if (sub == RawSubmitStatus::LOCAL_REJECTED) {
            const bool spuriousReply = pending_.completed;
            pending_ = PendingCall{};
            if (spuriousReply) {
                return {TransportStatus::FAILED, kTransportErrSubmitFailed, {}};
            }
            return {TransportStatus::LOCAL_REJECTED, kTransportErrLocalRejected, {}};
        }
        if (sub == RawSubmitStatus::TRANSPORT_ERROR) {
            pending_ = PendingCall{};
            return {TransportStatus::FAILED, kTransportErrSubmitFailed, {}};
        }

        const auto deadline = std::chrono::steady_clock::now() + timeout_;
        cv_.wait_until(lock, deadline, [&]() { return pending_.completed || radioDied_; });

        if (!pending_.completed) {
            pending_ = PendingCall{};
            if (radioDied_) {
                return {TransportStatus::FAILED, kTransportErrRadioDied, {}};
            }
            return {TransportStatus::TIMEOUT, kTransportErrTimeout, {}};
        }

        const int32_t radioErr = pending_.radioError;
        const bool oversized = pending_.oversized;
        std::vector<uint8_t> payload = std::move(pending_.payload);
        pending_ = PendingCall{};

        if (radioDied_) {
            return {TransportStatus::FAILED, kTransportErrRadioDied, {}};
        }
        if (oversized) {
            return {TransportStatus::FAILED, kTransportErrOversizedPayload, {}};
        }
        if (radioErr != 0) {
            return {TransportStatus::FAILED, radioErr, {}};
        }
        return {TransportStatus::OK, 0, std::move(payload)};
    }

    ISehRawSubmitter& submitter_;
    const ISehFrameEncoder& encoder_;
    const std::chrono::milliseconds timeout_;

    std::mutex mutex_;
    std::condition_variable cv_;
    uint64_t activeGeneration_;
    int32_t nextSerial_ = kFirstEngineeringSerial;
    bool radioDied_ = false;
    PendingCall pending_;
};

}  // namespace smd
