#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace smd {

using TokenId = uint64_t;
inline constexpr TokenId kInvalidToken = 0;
inline constexpr size_t kMaxStringInputLen = 256;

enum class SessionState : int32_t {
    COLD_START_REQUIRED = 1,
    IDLE = 2,
    ACTIVE = 3,
    UNVERIFIED_BLOCKED = 4,
    RADIO_UNAVAILABLE = 5,
};

inline const char* sessionStateName(SessionState s) {
    switch (s) {
        case SessionState::COLD_START_REQUIRED: return "COLD_START_REQUIRED";
        case SessionState::IDLE: return "IDLE";
        case SessionState::ACTIVE: return "ACTIVE";
        case SessionState::UNVERIFIED_BLOCKED: return "UNVERIFIED_BLOCKED";
        case SessionState::RADIO_UNAVAILABLE: return "RADIO_UNAVAILABLE";
    }
    return "UNKNOWN";
}

enum class SessionStatus : int32_t {
    OK = 0,
    ERR_INVALID_TOKEN = 1,
    ERR_INVALID_ARG = 2,
    ERR_COLD_START_REQUIRED = 3,
    ERR_UNVERIFIED_BLOCKED = 4,
    ERR_RADIO_UNAVAILABLE = 5,
    ERR_BUSY = 6,
    ERR_NO_ACTIVE_SESSION = 7,
    ERR_NOT_OWNER = 8,
    ERR_STALE_GEN = 9,
    ERR_INVALID_STATE = 10,
    ERR_TRANSPORT_FAILED = 11,
    ERR_TRANSPORT_TIMEOUT = 12,
    ERR_CLIENT_DIED_IN_FLIGHT = 13,
    ERR_REFRESH_REJECTED = 14,
};

inline const char* sessionStatusName(SessionStatus s) {
    switch (s) {
        case SessionStatus::OK: return "OK";
        case SessionStatus::ERR_INVALID_TOKEN: return "ERR_INVALID_TOKEN";
        case SessionStatus::ERR_INVALID_ARG: return "ERR_INVALID_ARG";
        case SessionStatus::ERR_COLD_START_REQUIRED: return "ERR_COLD_START_REQUIRED";
        case SessionStatus::ERR_UNVERIFIED_BLOCKED: return "ERR_UNVERIFIED_BLOCKED";
        case SessionStatus::ERR_RADIO_UNAVAILABLE: return "ERR_RADIO_UNAVAILABLE";
        case SessionStatus::ERR_BUSY: return "ERR_BUSY";
        case SessionStatus::ERR_NO_ACTIVE_SESSION: return "ERR_NO_ACTIVE_SESSION";
        case SessionStatus::ERR_NOT_OWNER: return "ERR_NOT_OWNER";
        case SessionStatus::ERR_STALE_GEN: return "ERR_STALE_GEN";
        case SessionStatus::ERR_INVALID_STATE: return "ERR_INVALID_STATE";
        case SessionStatus::ERR_TRANSPORT_FAILED: return "ERR_TRANSPORT_FAILED";
        case SessionStatus::ERR_TRANSPORT_TIMEOUT: return "ERR_TRANSPORT_TIMEOUT";
        case SessionStatus::ERR_CLIENT_DIED_IN_FLIGHT: return "ERR_CLIENT_DIED_IN_FLIGHT";
        case SessionStatus::ERR_REFRESH_REJECTED: return "ERR_REFRESH_REJECTED";
    }
    return "ERR_UNKNOWN";
}

enum class UnverifiedReason : int32_t {
    NONE = 0,
    CLOSE_UNVERIFIED = 1,
    CLIENT_DIED = 2,
    CLIENT_DIED_IN_FLIGHT = 3,
    TRANSPORT_FAILURE = 4,
    TRANSPORT_TIMEOUT = 5,
};

inline const char* unverifiedReasonName(UnverifiedReason r) {
    switch (r) {
        case UnverifiedReason::NONE: return "NONE";
        case UnverifiedReason::CLOSE_UNVERIFIED: return "CLOSE_UNVERIFIED";
        case UnverifiedReason::CLIENT_DIED: return "CLIENT_DIED";
        case UnverifiedReason::CLIENT_DIED_IN_FLIGHT: return "CLIENT_DIED_IN_FLIGHT";
        case UnverifiedReason::TRANSPORT_FAILURE: return "TRANSPORT_FAILURE";
        case UnverifiedReason::TRANSPORT_TIMEOUT: return "TRANSPORT_TIMEOUT";
    }
    return "UNKNOWN";
}

enum class TransportStatus : int32_t {
    OK = 0,
    LOCAL_REJECTED = 1,  // Failed strictly before RIL/CP dispatch.
    FAILED = 2,          // Dispatched or ambiguous transport failure.
    TIMEOUT = 3,         // Timed out waiting for modem response.
};

struct TransportResponse {
    TransportStatus status = TransportStatus::FAILED;
    int32_t transportCode = 0;
    std::vector<uint8_t> payload;
};

class IRawServiceModeTransport {
public:
    virtual ~IRawServiceModeTransport() = default;
    virtual TransportResponse openSession(int32_t slotIndex, int32_t modeType, int32_t subType) = 0;
    virtual TransportResponse refreshScreen(int32_t slotIndex, int32_t modeType) = 0;
    virtual TransportResponse sendKey(int32_t slotIndex, int32_t modeType, int32_t keyCode) = 0;
    virtual TransportResponse sendString(int32_t slotIndex, int32_t modeType, const std::string& input) = 0;
    virtual TransportResponse sendRawFrame(int32_t slotIndex, const std::vector<uint8_t>& frame) = 0;
    virtual TransportResponse closeSession(int32_t slotIndex, int32_t modeType, int32_t subType) = 0;
    // Fire-and-forget best-effort EXIT sent after timeout or rejected request so the modem
    // is not left stuck in ServiceMode. Default no-op keeps minimal test mocks compatible.
    virtual void sendExitBestEffort(int32_t /*slotIndex*/, int32_t /*modeType*/, int32_t /*subType*/) {}
};

class IDeathRegistry {
public:
    virtual ~IDeathRegistry() = default;
    virtual bool linkToken(TokenId token) = 0;
    virtual void unlinkToken(TokenId token) = 0;
};

struct SessionSnapshot {
    SessionState state = SessionState::COLD_START_REQUIRED;
    int64_t sessionGen = 0;
    int32_t activeSlot = -1;
    UnverifiedReason unverifiedReason = UnverifiedReason::NONE;
};

struct SessionResult {
    SessionStatus status = SessionStatus::ERR_INVALID_STATE;
    SessionState state = SessionState::COLD_START_REQUIRED;
    int64_t sessionGen = 0;
    UnverifiedReason unverifiedReason = UnverifiedReason::NONE;
    int32_t transportCode = 0;
    std::vector<uint8_t> payload;
};

// Ported from reference/include/EngineeringSessionCore.h.
// Preserves the BGYI3 close/timeout/death UNVERIFIED_BLOCKED latch invariant.
class EngineeringSessionCore final {
public:
    EngineeringSessionCore(int32_t slotCount,
                           IRawServiceModeTransport& transport,
                           IDeathRegistry& deathRegistry)
        : slotCount_(slotCount > 0 ? slotCount : 0),
          transport_(transport),
          deathRegistry_(deathRegistry) {}

    SessionState getState() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return radioDied_ ? SessionState::RADIO_UNAVAILABLE : state_;
    }

    SessionSnapshot getSnapshot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        const SessionState st = radioDied_ ? SessionState::RADIO_UNAVAILABLE : state_;
        const bool isActive = (st == SessionState::ACTIVE);
        return {
            st,
            isActive ? sessionGen_ : 0,
            isActive ? activeSlot_ : -1,
            st == SessionState::UNVERIFIED_BLOCKED ? unverifiedReason_ : UnverifiedReason::NONE,
        };
    }

    SessionStatus acknowledgeColdStart(TokenId clientToken) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (clientToken == kInvalidToken) return SessionStatus::ERR_INVALID_TOKEN;
        if (radioDied_ || state_ == SessionState::RADIO_UNAVAILABLE) {
            return SessionStatus::ERR_RADIO_UNAVAILABLE;
        }
        if (inFlight_) return SessionStatus::ERR_BUSY;
        if (state_ != SessionState::COLD_START_REQUIRED) {
            return SessionStatus::ERR_INVALID_STATE;
        }
        state_ = SessionState::IDLE;
        return SessionStatus::OK;
    }

    SessionStatus acknowledgeUnverifiedBlock(TokenId clientToken) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (clientToken == kInvalidToken) return SessionStatus::ERR_INVALID_TOKEN;
        if (radioDied_ || state_ == SessionState::RADIO_UNAVAILABLE) {
            return SessionStatus::ERR_RADIO_UNAVAILABLE;
        }
        if (inFlight_) return SessionStatus::ERR_BUSY;
        if (state_ != SessionState::UNVERIFIED_BLOCKED) {
            return SessionStatus::ERR_INVALID_STATE;
        }
        state_ = SessionState::IDLE;
        unverifiedReason_ = UnverifiedReason::NONE;
        return SessionStatus::OK;
    }

    SessionResult openSession(TokenId clientToken,
                              int32_t slotIndex,
                              int32_t modeType,
                              int32_t subType) {
        int64_t gen = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (clientToken == kInvalidToken) {
                return makeErrLocked(SessionStatus::ERR_INVALID_TOKEN);
            }
            if (slotIndex < 0 || slotIndex >= slotCount_) {
                return makeErrLocked(SessionStatus::ERR_INVALID_ARG);
            }
            if (radioDied_ || state_ == SessionState::RADIO_UNAVAILABLE) {
                return makeErrLocked(SessionStatus::ERR_RADIO_UNAVAILABLE);
            }
            if (inFlight_) return makeErrLocked(SessionStatus::ERR_BUSY);
            if (state_ == SessionState::COLD_START_REQUIRED) {
                return makeErrLocked(SessionStatus::ERR_COLD_START_REQUIRED);
            }
            if (state_ == SessionState::UNVERIFIED_BLOCKED) {
                return makeErrLocked(SessionStatus::ERR_UNVERIFIED_BLOCKED);
            }
            if (state_ == SessionState::ACTIVE) {
                return makeErrLocked(SessionStatus::ERR_BUSY);
            }
            inFlight_ = true;
            ownerToken_ = clientToken;
            activeSlot_ = slotIndex;
            activeModeType_ = modeType;
            activeSubType_ = subType;
            ownerDiedDuringFlight_ = false;
            gen = ++sessionGen_;
        }

        if (!deathRegistry_.linkToken(clientToken)) {
            std::lock_guard<std::mutex> lock(mutex_);
            inFlight_ = false;
            clearActiveLocked();
            if (radioDied_) {
                state_ = SessionState::RADIO_UNAVAILABLE;
                return makeErrLocked(SessionStatus::ERR_RADIO_UNAVAILABLE);
            }
            return makeErrLocked(SessionStatus::ERR_CLIENT_DIED_IN_FLIGHT);
        }

        bool abortBeforeTransport = false;
        bool abortRadioDead = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (radioDied_ || ownerDiedDuringFlight_) {
                abortBeforeTransport = true;
                abortRadioDead = radioDied_;
                clearActiveLocked();
                if (abortRadioDead) state_ = SessionState::RADIO_UNAVAILABLE;
            }
        }
        if (abortBeforeTransport) {
            deathRegistry_.unlinkToken(clientToken);
            std::lock_guard<std::mutex> lock(mutex_);
            inFlight_ = false;
            if (radioDied_) {
                state_ = SessionState::RADIO_UNAVAILABLE;
                abortRadioDead = true;
            }
            return makeErrLocked(abortRadioDead ? SessionStatus::ERR_RADIO_UNAVAILABLE
                                                : SessionStatus::ERR_CLIENT_DIED_IN_FLIGHT);
        }

        TransportResponse tRes = transport_.openSession(slotIndex, modeType, subType);

        bool needUnlink = false;
        bool needBestEffortClose = false;
        bool needBestEffortExitNoWait = false;
        SessionStatus outStatus = SessionStatus::OK;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (radioDied_) {
                state_ = SessionState::RADIO_UNAVAILABLE;
                clearActiveLocked();
                needUnlink = true;
                outStatus = SessionStatus::ERR_RADIO_UNAVAILABLE;
            } else if (ownerDiedDuringFlight_) {
                state_ = SessionState::UNVERIFIED_BLOCKED;
                unverifiedReason_ = UnverifiedReason::CLIENT_DIED_IN_FLIGHT;
                clearActiveLocked();
                needUnlink = true;
                needBestEffortClose = (tRes.status == TransportStatus::OK);
                outStatus = SessionStatus::ERR_CLIENT_DIED_IN_FLIGHT;
            } else if (tRes.status == TransportStatus::OK) {
                state_ = SessionState::ACTIVE;
                inFlight_ = false;
                return {SessionStatus::OK, state_, gen, UnverifiedReason::NONE,
                        tRes.transportCode, std::move(tRes.payload)};
            } else {
                clearActiveLocked();
                needUnlink = true;
                if (tRes.status == TransportStatus::LOCAL_REJECTED) {
                    outStatus = SessionStatus::ERR_TRANSPORT_FAILED;
                } else {
                    state_ = SessionState::UNVERIFIED_BLOCKED;
                    unverifiedReason_ = (tRes.status == TransportStatus::TIMEOUT)
                                            ? UnverifiedReason::TRANSPORT_TIMEOUT
                                            : UnverifiedReason::TRANSPORT_FAILURE;
                    needBestEffortExitNoWait = true;
                    outStatus = (tRes.status == TransportStatus::TIMEOUT)
                                    ? SessionStatus::ERR_TRANSPORT_TIMEOUT
                                    : SessionStatus::ERR_TRANSPORT_FAILED;
                }
            }
        }

        if (needBestEffortClose) {
            (void)transport_.closeSession(slotIndex, modeType, subType);
        } else if (needBestEffortExitNoWait) {
            transport_.sendExitBestEffort(slotIndex, modeType, subType);
        }
        if (needUnlink) {
            deathRegistry_.unlinkToken(clientToken);
        }
        std::lock_guard<std::mutex> lock(mutex_);
        inFlight_ = false;
        if (radioDied_) {
            state_ = SessionState::RADIO_UNAVAILABLE;
            outStatus = SessionStatus::ERR_RADIO_UNAVAILABLE;
        }
        return {outStatus, state_, 0,
                state_ == SessionState::UNVERIFIED_BLOCKED ? unverifiedReason_
                                                           : UnverifiedReason::NONE,
                tRes.transportCode, {}};
    }

    SessionResult refreshScreen(TokenId clientToken, int64_t sessionGen) {
        return runActiveCommand(clientToken, sessionGen, [&](int32_t slot, int32_t mode) {
            return transport_.refreshScreen(slot, mode);
        }, true);
    }

    SessionResult sendKey(TokenId clientToken, int64_t sessionGen, int32_t keyCode) {
        return runActiveCommand(clientToken, sessionGen, [&](int32_t slot, int32_t mode) {
            return transport_.sendKey(slot, mode, keyCode);
        });
    }

    SessionResult sendString(TokenId clientToken, int64_t sessionGen, const std::string& input) {
        if (input.empty() || input.size() > kMaxStringInputLen ||
            input.find('\0') != std::string::npos) {
            std::lock_guard<std::mutex> lock(mutex_);
            return makeErrLocked(SessionStatus::ERR_INVALID_ARG);
        }
        return runActiveCommand(clientToken, sessionGen, [&](int32_t slot, int32_t mode) {
            return transport_.sendString(slot, mode, input);
        });
    }

    SessionResult sendRawFrame(TokenId clientToken,
                               int64_t sessionGen,
                               const std::vector<uint8_t>& frame) {
        if (frame.empty()) {
            std::lock_guard<std::mutex> lock(mutex_);
            return makeErrLocked(SessionStatus::ERR_INVALID_ARG);
        }
        const bool isRefresh = (frame.size() == 7 && frame[0] == 0x01 && frame[1] == 0x03
                                && frame[2] == 0x00 && frame[3] == 0x07 && frame[6] == 0x01);
        return runActiveCommand(clientToken, sessionGen, [&](int32_t slot, int32_t) {
            return transport_.sendRawFrame(slot, frame);
        }, isRefresh);
    }

    SessionStatus closeSession(TokenId clientToken, int64_t sessionGen) {
        int32_t slot = -1;
        int32_t modeType = 0;
        int32_t subType = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const SessionStatus pre = validateActiveOwnerLocked(clientToken, sessionGen);
            if (pre != SessionStatus::OK) return pre;
            inFlight_ = true;
            ownerDiedDuringFlight_ = false;
            slot = activeSlot_;
            modeType = activeModeType_;
            subType = activeSubType_;
        }

        TransportResponse tRes = transport_.closeSession(slot, modeType, subType);

        SessionStatus outStatus = SessionStatus::OK;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            clearActiveLocked();
            if (radioDied_) {
                state_ = SessionState::RADIO_UNAVAILABLE;
                outStatus = SessionStatus::ERR_RADIO_UNAVAILABLE;
            } else {
                state_ = SessionState::UNVERIFIED_BLOCKED;
                if (ownerDiedDuringFlight_) {
                    unverifiedReason_ = UnverifiedReason::CLIENT_DIED_IN_FLIGHT;
                    outStatus = SessionStatus::ERR_CLIENT_DIED_IN_FLIGHT;
                } else if (tRes.status == TransportStatus::OK) {
                    unverifiedReason_ = UnverifiedReason::CLOSE_UNVERIFIED;
                    outStatus = SessionStatus::OK;
                } else if (tRes.status == TransportStatus::TIMEOUT) {
                    unverifiedReason_ = UnverifiedReason::TRANSPORT_TIMEOUT;
                    outStatus = SessionStatus::ERR_TRANSPORT_TIMEOUT;
                } else {
                    unverifiedReason_ = UnverifiedReason::TRANSPORT_FAILURE;
                    outStatus = SessionStatus::ERR_TRANSPORT_FAILED;
                }
            }
        }

        deathRegistry_.unlinkToken(clientToken);

        std::lock_guard<std::mutex> lock(mutex_);
        inFlight_ = false;
        if (radioDied_) {
            state_ = SessionState::RADIO_UNAVAILABLE;
            return SessionStatus::ERR_RADIO_UNAVAILABLE;
        }
        return outStatus;
    }

    // Tears down an active session locally when the modem already exited ("End service mode"),
    // unlinking the client token without sending a redundant EXIT frame or clearing radioDied_.
    SessionStatus closeSessionLocal(TokenId clientToken, int64_t sessionGen) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const SessionStatus pre = validateActiveOwnerLocked(clientToken, sessionGen);
            if (pre != SessionStatus::OK) return pre;
            clearActiveLocked();
            state_ = SessionState::IDLE;
            unverifiedReason_ = UnverifiedReason::NONE;
            ownerDiedDuringFlight_ = false;
        }
        deathRegistry_.unlinkToken(clientToken);
        std::lock_guard<std::mutex> lock(mutex_);
        if (radioDied_) {
            state_ = SessionState::RADIO_UNAVAILABLE;
            return SessionStatus::ERR_RADIO_UNAVAILABLE;
        }
        return SessionStatus::OK;
    }

    void onClientDied(TokenId clientToken) {
        int32_t slotToClose = -1;
        int32_t modeToClose = 0;
        int32_t subToClose = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (clientToken == kInvalidToken || clientToken != ownerToken_) return;
            if (radioDied_) return;
            if (inFlight_) {
                ownerDiedDuringFlight_ = true;
                return;
            }
            if (state_ != SessionState::ACTIVE) return;
            slotToClose = activeSlot_;
            modeToClose = activeModeType_;
            subToClose = activeSubType_;
            inFlight_ = true;
            state_ = SessionState::UNVERIFIED_BLOCKED;
            unverifiedReason_ = UnverifiedReason::CLIENT_DIED;
            clearActiveLocked();
        }

        (void)transport_.closeSession(slotToClose, modeToClose, subToClose);
        deathRegistry_.unlinkToken(clientToken);

        std::lock_guard<std::mutex> lock(mutex_);
        inFlight_ = false;
        if (radioDied_) {
            state_ = SessionState::RADIO_UNAVAILABLE;
        }
    }

    void onRadioDied() {
        TokenId tokenToUnlink = kInvalidToken;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            radioDied_ = true;
            if (inFlight_) return;
            state_ = SessionState::RADIO_UNAVAILABLE;
            tokenToUnlink = ownerToken_;
            clearActiveLocked();
            if (tokenToUnlink != kInvalidToken) {
                inFlight_ = true;
            }
        }
        if (tokenToUnlink != kInvalidToken) {
            deathRegistry_.unlinkToken(tokenToUnlink);
            std::lock_guard<std::mutex> lock(mutex_);
            inFlight_ = false;
        }
    }

    // Allows recovery after a fresh radio HAL generation is acquired post-rild restart.
    bool resetAfterRadioRestart() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (inFlight_) return false;
        radioDied_ = false;
        state_ = SessionState::COLD_START_REQUIRED;
        unverifiedReason_ = UnverifiedReason::NONE;
        clearActiveLocked();
        ownerDiedDuringFlight_ = false;
        return true;
    }

private:
    template <typename Fn>
    SessionResult runActiveCommand(TokenId clientToken, int64_t sessionGen, Fn&& fn,
                                   bool isRefresh = false) {
        int32_t slot = -1;
        int32_t modeType = 0;
        int32_t subType = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const SessionStatus pre = validateActiveOwnerLocked(clientToken, sessionGen);
            if (pre != SessionStatus::OK) return makeErrLocked(pre);
            inFlight_ = true;
            ownerDiedDuringFlight_ = false;
            slot = activeSlot_;
            modeType = activeModeType_;
            subType = activeSubType_;
        }

        TransportResponse tRes = fn(slot, modeType);

        bool needUnlink = false;
        bool needBestEffortClose = false;
        bool needBestEffortExitNoWait = false;
        SessionStatus outStatus = SessionStatus::OK;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (radioDied_) {
                state_ = SessionState::RADIO_UNAVAILABLE;
                clearActiveLocked();
                needUnlink = true;
                outStatus = SessionStatus::ERR_RADIO_UNAVAILABLE;
            } else if (ownerDiedDuringFlight_) {
                state_ = SessionState::UNVERIFIED_BLOCKED;
                unverifiedReason_ = UnverifiedReason::CLIENT_DIED_IN_FLIGHT;
                clearActiveLocked();
                needUnlink = true;
                needBestEffortClose = (tRes.status == TransportStatus::OK);
                outStatus = SessionStatus::ERR_CLIENT_DIED_IN_FLIGHT;
            } else if (tRes.status == TransportStatus::OK) {
                inFlight_ = false;
                return {SessionStatus::OK, state_, sessionGen, UnverifiedReason::NONE,
                        tRes.transportCode, std::move(tRes.payload)};
            } else if (tRes.status == TransportStatus::LOCAL_REJECTED) {
                inFlight_ = false;
                return {SessionStatus::ERR_INVALID_ARG, state_, sessionGen, UnverifiedReason::NONE,
                        tRes.transportCode, {}};
            } else if (isRefresh && tRes.status == TransportStatus::FAILED
                       && tRes.transportCode > 0) {
                // Explicit RIL rejection of a read-only refresh leaves the modem session intact
                // so the client can retry once without tearing down ServiceMode.
                inFlight_ = false;
                return {SessionStatus::ERR_REFRESH_REJECTED, state_, sessionGen, UnverifiedReason::NONE,
                        tRes.transportCode, {}};
            } else {
                state_ = SessionState::UNVERIFIED_BLOCKED;
                unverifiedReason_ = (tRes.status == TransportStatus::TIMEOUT)
                                        ? UnverifiedReason::TRANSPORT_TIMEOUT
                                        : UnverifiedReason::TRANSPORT_FAILURE;
                clearActiveLocked();
                needUnlink = true;
                needBestEffortExitNoWait = true;
                outStatus = (tRes.status == TransportStatus::TIMEOUT)
                                ? SessionStatus::ERR_TRANSPORT_TIMEOUT
                                : SessionStatus::ERR_TRANSPORT_FAILED;
            }
        }

        if (needBestEffortClose) {
            (void)transport_.closeSession(slot, modeType, subType);
        } else if (needBestEffortExitNoWait) {
            transport_.sendExitBestEffort(slot, modeType, subType);
        }
        if (needUnlink) {
            deathRegistry_.unlinkToken(clientToken);
        }
        std::lock_guard<std::mutex> lock(mutex_);
        inFlight_ = false;
        if (radioDied_) {
            state_ = SessionState::RADIO_UNAVAILABLE;
            outStatus = SessionStatus::ERR_RADIO_UNAVAILABLE;
        }
        return {outStatus, state_, 0,
                state_ == SessionState::UNVERIFIED_BLOCKED ? unverifiedReason_
                                                           : UnverifiedReason::NONE,
                tRes.transportCode, {}};
    }

    void clearActiveLocked() {
        ownerToken_ = kInvalidToken;
        activeSlot_ = -1;
        activeModeType_ = 0;
        activeSubType_ = 0;
    }

    SessionStatus validateActiveOwnerLocked(TokenId clientToken, int64_t sessionGen) const {
        if (clientToken == kInvalidToken) return SessionStatus::ERR_INVALID_TOKEN;
        if (radioDied_ || state_ == SessionState::RADIO_UNAVAILABLE) {
            return SessionStatus::ERR_RADIO_UNAVAILABLE;
        }
        if (state_ == SessionState::COLD_START_REQUIRED) {
            return SessionStatus::ERR_COLD_START_REQUIRED;
        }
        if (state_ == SessionState::UNVERIFIED_BLOCKED) {
            return SessionStatus::ERR_UNVERIFIED_BLOCKED;
        }
        if (state_ != SessionState::ACTIVE) {
            return SessionStatus::ERR_NO_ACTIVE_SESSION;
        }
        if (clientToken != ownerToken_) return SessionStatus::ERR_NOT_OWNER;
        if (sessionGen != sessionGen_) return SessionStatus::ERR_STALE_GEN;
        if (inFlight_) return SessionStatus::ERR_BUSY;
        return SessionStatus::OK;
    }

    SessionResult makeErrLocked(SessionStatus st) const {
        const SessionState cur = radioDied_ ? SessionState::RADIO_UNAVAILABLE : state_;
        const UnverifiedReason ur =
                (cur == SessionState::UNVERIFIED_BLOCKED) ? unverifiedReason_
                                                          : UnverifiedReason::NONE;
        return {st, cur, 0, ur, 0, {}};
    }

    mutable std::mutex mutex_;
    const int32_t slotCount_;
    IRawServiceModeTransport& transport_;
    IDeathRegistry& deathRegistry_;

    SessionState state_ = SessionState::COLD_START_REQUIRED;
    UnverifiedReason unverifiedReason_ = UnverifiedReason::NONE;
    TokenId ownerToken_ = kInvalidToken;
    int64_t sessionGen_ = 0;
    int32_t activeSlot_ = -1;
    int32_t activeModeType_ = 0;
    int32_t activeSubType_ = 0;
    bool inFlight_ = false;
    bool ownerDiedDuringFlight_ = false;
    bool radioDied_ = false;
};

}  // namespace smd
