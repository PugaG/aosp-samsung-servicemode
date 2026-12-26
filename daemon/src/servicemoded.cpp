#include "EngineeringSessionCore.h"
#include "HalDispatch.h"
#include "HalProbe.h"
#include "OemRawTransport.h"
#include "PeerAuth.h"
#include "Protocol.h"
#include "SamsungOemFrameEncoder.h"

#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/xattr.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {

std::atomic<bool> gStop{false};
std::atomic<smd::TokenId> gNextToken{1};

void onSignal(int) {
    gStop.store(true);
}

bool readExact(int fd, int serverFd, uint8_t* dst, size_t n, int timeoutMs) {
    size_t got = 0;
    const auto hasDeadline = (timeoutMs >= 0);
    const auto deadline = std::chrono::steady_clock::now()
            + std::chrono::milliseconds(hasDeadline ? timeoutMs : 0);
    while (got < n && !gStop.load()) {
        struct pollfd pfds[2] {};
        pfds[0].fd = fd;
        pfds[0].events = POLLIN | POLLHUP | POLLERR;
        nfds_t nfds = 1;
        if (serverFd >= 0) {
            pfds[1].fd = serverFd;
            pfds[1].events = POLLIN;
            nfds = 2;
        }
        int stepMs = 500;
        if (hasDeadline) {
            auto remainMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - std::chrono::steady_clock::now()).count();
            if (remainMs <= 0) return false;
            stepMs = (remainMs < 500) ? static_cast<int>(remainMs) : 500;
        }
        int rc = poll(pfds, nfds, stepMs);
        if (rc == 0) {
            if (hasDeadline && std::chrono::steady_clock::now() >= deadline) return false;
            continue;
        }
        if (rc < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        // Check client socket (pfds[0]) BEFORE serverFd (pfds[1]) so a simultaneous
        // close+reconnect leaves the new connection safely queued for the main accept loop
        // instead of spuriously rejecting it with ERR_BUSY.
        if (pfds[0].revents & (POLLHUP | POLLERR)) {
            if (!(pfds[0].revents & POLLIN)) return false;
        }
        if (pfds[0].revents & POLLIN) {
            ssize_t r = recv(fd, dst + got, n - got, 0);
            if (r <= 0) return false;
            got += static_cast<size_t>(r);
            continue;
        }
        if (nfds == 2 && (pfds[1].revents & POLLIN)) {
            int extra = accept4(serverFd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
            if (extra >= 0) {
                auto busy = smd::encodeErrorFrame(
                        smd::ErrCode::BUSY, smd::kSlotNone, "daemon_busy_single_client");
                (void)send(extra, busy.data(), busy.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
                close(extra);
            }
        }
    }
    return got == n;
}

bool writeAll(int fd, const uint8_t* src, size_t n) {
    size_t sent = 0;
    while (sent < n) {
        ssize_t w = send(fd, src + sent, n - sent, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        sent += static_cast<size_t>(w);
    }
    return true;
}

bool writeVecAll(int fd, const uint8_t* hdr, size_t hdrLen,
                 const uint8_t* body, size_t bodyLen) {
    const size_t total = hdrLen + bodyLen;
    size_t sent = 0;
    while (sent < total) {
        struct iovec iov[2];
        int iovCnt = 0;
        if (sent < hdrLen) {
            iov[iovCnt].iov_base = const_cast<uint8_t*>(hdr + sent);
            iov[iovCnt].iov_len = hdrLen - sent;
            ++iovCnt;
            if (bodyLen > 0) {
                iov[iovCnt].iov_base = const_cast<uint8_t*>(body);
                iov[iovCnt].iov_len = bodyLen;
                ++iovCnt;
            }
        } else {
            size_t bodyOff = sent - hdrLen;
            iov[0].iov_base = const_cast<uint8_t*>(body + bodyOff);
            iov[0].iov_len = bodyLen - bodyOff;
            iovCnt = 1;
        }
        struct msghdr msg {};
        msg.msg_iov = iov;
        msg.msg_iovlen = static_cast<size_t>(iovCnt);
        ssize_t w = sendmsg(fd, &msg, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        sent += static_cast<size_t>(w);
    }
    return true;
}

bool gVerbose = false;
bool gSocketLabelOk = false;

bool isLiveAidlBridgePresent() {
    std::string aidlList = smd::runCmdTrimmed(
            "/system/bin/timeout 2 /system/bin/service list 2>/dev/null | grep -i 'ISehRadioBridge' || true", 2048);
    return aidlList.find("ISehRadioBridge/slot1") != std::string::npos ||
           aidlList.find("ISehRadioBridge/slot2") != std::string::npos;
}

bool writeVecNonBlocking(int fd, const uint8_t* hdr, size_t hdrLen,
                         const uint8_t* body, size_t bodyLen) {
    const size_t total = hdrLen + bodyLen;
    size_t sent = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (sent < total) {
        struct iovec iov[2];
        int iovCnt = 0;
        if (sent < hdrLen) {
            iov[iovCnt].iov_base = const_cast<uint8_t*>(hdr + sent);
            iov[iovCnt].iov_len = hdrLen - sent;
            ++iovCnt;
            if (bodyLen > 0) {
                iov[iovCnt].iov_base = const_cast<uint8_t*>(body);
                iov[iovCnt].iov_len = bodyLen;
                ++iovCnt;
            }
        } else {
            size_t bodyOff = sent - hdrLen;
            iov[0].iov_base = const_cast<uint8_t*>(body + bodyOff);
            iov[0].iov_len = bodyLen - bodyOff;
            iovCnt = 1;
        }
        struct msghdr msg {};
        msg.msg_iov = iov;
        msg.msg_iovlen = static_cast<size_t>(iovCnt);
        ssize_t w = sendmsg(fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (sent == 0) {
                    return false;  // Nothing touched the wire: safe to drop IND_EVENT.
                }
                auto now = std::chrono::steady_clock::now();
                auto remainMs = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
                if (remainMs <= 0) {
                    shutdown(fd, SHUT_RDWR);
                    return false;
                }
                struct pollfd pfd {};
                pfd.fd = fd;
                pfd.events = POLLOUT;
                int prc = poll(&pfd, 1, static_cast<int>(remainMs));
                if (prc < 0 && errno == EINTR) continue;
                if (prc <= 0 || (pfd.revents & (POLLERR | POLLHUP))) {
                    shutdown(fd, SHUT_RDWR);
                    return false;
                }
                continue;
            }
            if (sent > 0) shutdown(fd, SHUT_RDWR);
            return false;
        }
        if (w == 0) {
            if (sent > 0) shutdown(fd, SHUT_RDWR);
            return false;
        }
        sent += static_cast<size_t>(w);
    }
    return true;
}

bool readFrame(int fd, int serverFd, smd::Frame* out, int timeoutMs = 15000) {
    uint8_t hdr[smd::kHeaderBytes];
    // Wait indefinitely only for the first byte (idle between requests); once a frame
    // starts arriving, bound the remaining header and payload reads to prevent a stalled
    // client from holding the single-client socket forever.
    if (!readExact(fd, serverFd, hdr, 1, timeoutMs)) return false;
    const int bodyTimeoutMs = (timeoutMs < 0) ? 5000 : timeoutMs;
    if (!readExact(fd, serverFd, hdr + 1, smd::kHeaderBytes - 1, bodyTimeoutMs)) return false;
    if (hdr[0] != smd::kMagic || hdr[1] != smd::kVersion) return false;
    uint32_t len = smd::readLe32(hdr + 4);
    if (len > smd::kMaxPayloadBytes) return false;
    out->magic = hdr[0];
    out->version = hdr[1];
    out->type = static_cast<smd::MsgType>(hdr[2]);
    out->slot = hdr[3];
    out->payload.resize(len);
    if (len > 0 && !readExact(fd, serverFd, out->payload.data(), len, bodyTimeoutMs)) {
        return false;
    }
    return true;
}

smd::HalBackend detectPreferredBackend() {
    // 1. Prefer live HIDL ISehBridge (verified in hwservicemanager via lshal -i).
    bool hasLshal = (::access("/system/bin/lshal", X_OK) == 0);
    std::string lshalOut;
    if (hasLshal) {
        lshalOut = smd::runCmdTrimmed(
                "/system/bin/timeout 2 /system/bin/lshal -i 2>/dev/null | grep -i 'vendor.samsung.hardware.radio' || true", 8192);
        if (lshalOut.find("radio.bridge@2.0::ISehBridge") != std::string::npos ||
            lshalOut.find("radio.bridge@2.1::ISehBridge") != std::string::npos) {
            return smd::HalBackend::HIDL_SEH_RADIO_2X;
        }
    }
    // 2. Next prefer live AIDL ISehRadioBridge (V1 NDK shim) — even on transitional ROMs
    //    that also expose legacy HIDL ISehRadio alongside AIDL ISehRadioBridge.
    std::string aidlList = smd::runCmdTrimmed(
            "/system/bin/timeout 2 /system/bin/service list 2>/dev/null | grep -iE 'ISehRadioBridge|ISehRadioNetwork' || true", 4096);
    if (aidlList.find("ISehRadioBridge/slot1") != std::string::npos ||
        aidlList.find("ISehRadioBridge/slot2") != std::string::npos) {
        return smd::HalBackend::AIDL_SEH_RADIO_BRIDGE;
    }
    // 3. Fallback to verified format="hidl" or AIDL bridge VINTF manifests (handles boot-order
    //    races when rild hasn't registered ISehRadioBridge/slot1 in servicemanager yet).
    const smd::VintfFlags& vintf = smd::getVintfFlags();
    if (vintf.aidlBridgeManifest) {
        return smd::HalBackend::AIDL_SEH_RADIO_BRIDGE;
    }
    if (lshalOut.find("ISehRadio") != std::string::npos ||
        vintf.hidlBridgeManifest || vintf.hidlRadioManifest) {
        return smd::HalBackend::HIDL_SEH_RADIO_2X;
    }
    if (aidlList.find("ISehRadioNetwork/slot1") != std::string::npos ||
        aidlList.find("ISehRadioNetwork/slot2") != std::string::npos ||
        vintf.aidlRadioManifest) {
        return smd::HalBackend::AIDL_SEH_RADIO_NETWORK;
    }
    return smd::HalBackend::NONE;
}

smd::ErrCode mapSessionStatusToWireError(smd::SessionStatus st) {
    switch (st) {
        case smd::SessionStatus::ERR_BUSY:
            return smd::ErrCode::BUSY;
        case smd::SessionStatus::ERR_TRANSPORT_TIMEOUT:
            return smd::ErrCode::TIMEOUT;
        case smd::SessionStatus::ERR_INVALID_ARG:
        case smd::SessionStatus::ERR_INVALID_TOKEN:
        case smd::SessionStatus::ERR_INVALID_STATE:
        case smd::SessionStatus::ERR_NO_ACTIVE_SESSION:
        case smd::SessionStatus::ERR_NOT_OWNER:
        case smd::SessionStatus::ERR_STALE_GEN:
        case smd::SessionStatus::ERR_REFRESH_REJECTED:
            return smd::ErrCode::BAD_FRAME;
        case smd::SessionStatus::ERR_UNVERIFIED_BLOCKED:
        case smd::SessionStatus::ERR_COLD_START_REQUIRED:
        case smd::SessionStatus::ERR_RADIO_UNAVAILABLE:
        case smd::SessionStatus::ERR_TRANSPORT_FAILED:
        case smd::SessionStatus::ERR_CLIENT_DIED_IN_FLIGHT:
            return smd::ErrCode::INTERNAL;
        case smd::SessionStatus::OK:
            return smd::ErrCode::INTERNAL;
    }
    return smd::ErrCode::INTERNAL;
}

struct ShimCallbackCtx {
    smd::OemRawTransport* transport = nullptr;
    smd::EngineeringSessionCore* core = nullptr;
    uint64_t radioGen = 1;
    std::mutex writeMutex;
    int activeClientFd = -1;
    int activeClientSlot = -1;
};

void logFrameHeader(const char* tag, uint8_t slot, const std::vector<uint8_t>& payload) {
    if (gVerbose && (payload.size() == 3400 || payload.size() == 3500
                     || payload.size() == 5040 || payload.size() == 5160)) {
        std::fprintf(stderr, "servicemoded: %s slot=%u len=%zu hdr0=0x%02x hdr1=0x%02x\n",
                     tag, slot, payload.size(), payload[0], payload[1]);
    }
}

void onShimRawIndication(void* ctx,
                         uint64_t /*generation*/,
                         int32_t slotIndex,
                         int32_t /*indicationType*/,
                         const int8_t* data,
                         size_t length) {
    auto* c = static_cast<ShimCallbackCtx*>(ctx);
    if (!c || data == nullptr || length == 0 || length > smd::kMaxPayloadBytes) return;
    // Unsolicited indications are strictly separate from pending request/response matching.
    std::lock_guard<std::mutex> lock(c->writeMutex);
    if (c->activeClientFd < 0 || c->activeClientSlot != slotIndex) return;
    uint8_t hdr[smd::kHeaderBytes];
    hdr[0] = smd::kMagic;
    hdr[1] = smd::kVersion;
    hdr[2] = static_cast<uint8_t>(smd::MsgType::IND_EVENT);
    hdr[3] = static_cast<uint8_t>(slotIndex);
    smd::writeLe32(hdr + 4, static_cast<uint32_t>(length));
    // Zero-copy scatter-gather write; drop best-effort indication if socket buffer is full.
    (void)writeVecNonBlocking(c->activeClientFd, hdr, sizeof(hdr),
                              reinterpret_cast<const uint8_t*>(data), length);
}

void onShimRawResponse(void* ctx,
                       uint64_t generation,
                       int32_t slotIndex,
                       int32_t responseType,
                       int32_t serial,
                       int32_t radioError,
                       const int8_t* data,
                       size_t length) {
    auto* c = static_cast<ShimCallbackCtx*>(ctx);
    if (!c || !c->transport) return;
    (void)c->transport->onHidlRawResponse(
            generation,
            slotIndex,
            static_cast<smd::RawResponseType>(responseType),
            serial,
            radioError,
            data,
            length);
}

void onShimRadioDied(void* ctx) {
    auto* c = static_cast<ShimCallbackCtx*>(ctx);
    if (!c) return;
    if (c->transport) c->transport->onRadioDied();
    if (c->core) c->core->onRadioDied();
}

void recycleShim(smd::MultiHalRawSubmitter& submitter, ShimCallbackCtx& shimCtx) {
    submitter.unloadShim();
    shimCtx.radioGen += 1;
    if (shimCtx.transport) {
        (void)shimCtx.transport->advanceRadioGeneration(shimCtx.radioGen);
    }
}

void handleClient(int fd,
                  int serverFd,
                  smd::PeerAuthenticator& auth,
                  const smd::PeerInfo& peer,
                  smd::EngineeringSessionCore& core,
                  smd::MultiHalRawSubmitter& submitter,
                  ShimCallbackCtx& shimCtx) {
    const smd::TokenId clientToken = gNextToken.fetch_add(1);
    std::fprintf(stderr, "servicemoded: accepted uid=%u pid=%d pkg=%s (%s)\n",
                 peer.uid, peer.pid, peer.packageName.c_str(), peer.reason.c_str());

    int64_t activeGen = 0;
    bool shimAttached = false;
    {
        std::lock_guard<std::mutex> lock(shimCtx.writeMutex);
        shimCtx.activeClientFd = fd;
        shimCtx.activeClientSlot = -1;
    }

    while (!gStop.load()) {
        smd::Frame req;
        // Bounded poll checking gStop and rejecting extra clients with ERR_BUSY.
        if (!readFrame(fd, serverFd, &req, -1)) {
            break;  // Disconnect / POLLHUP / daemon stop
        }

        std::vector<uint8_t> rsp;
        uint8_t rspHdr[smd::kHeaderBytes];
        std::vector<uint8_t> rspBody;
        bool useVec = false;
        int activateSlotAfterWrite = -1;
        switch (req.type) {
            case smd::MsgType::HELLO_REQ: {
                auto snap = core.getSnapshot();
                std::string probe = smd::buildProbeJson(
                        auth.hasPinnedCerts(),
                        smd::sessionStateName(snap.state),
                        gSocketLabelOk,
                        submitter.lastError());
                rsp = smd::encodeJsonFrame(smd::MsgType::HELLO_RSP, smd::kSlotNone, probe);
                break;
            }
            case smd::MsgType::PING: {
                static const char kPong[] = "pong";
                rsp = smd::encodeFrame(smd::MsgType::PONG, smd::kSlotNone,
                                       reinterpret_cast<const uint8_t*>(kPong),
                                       sizeof(kPong) - 1);
                break;
            }
            case smd::MsgType::OPEN_SESSION: {
                // ISehBridge@2.0 is separate from vendor.sehradiomanager (ISehRadio),
                // so we do NOT stop or hijack sehradiomanager.
                if (req.slot > 1) {
                    rsp = smd::encodeErrorFrame(
                            smd::ErrCode::BAD_FRAME, req.slot, "invalid_slot");
                    break;
                }
                int32_t modeType = smd::kVerifiedServiceModeType;
                int32_t subType = smd::kVerifiedServiceModeSubType;
                if (req.payload.size() >= 2) {
                    modeType = static_cast<int32_t>(req.payload[0]);
                    subType = static_cast<int32_t>(req.payload[1]);
                    if (!smd::SamsungOemFrameEncoder::isSupportedMode(modeType, subType)) {
                        rsp = smd::encodeErrorFrame(
                                smd::ErrCode::BAD_FRAME, req.slot, "invalid_mode");
                        break;
                    }
                }
                smd::HalBackend backend = submitter.backend();
                if (backend == smd::HalBackend::NONE ||
                    backend == smd::HalBackend::AIDL_SEH_RADIO_NETWORK) {
                    backend = detectPreferredBackend();
                    submitter.setBackend(backend);
                }
                if (core.getState() == smd::SessionState::RADIO_UNAVAILABLE) {
                    // Radio restarted (e.g. after vendor.sehradiomanager stop); recycle shim & generation.
                    recycleShim(submitter, shimCtx);
                    shimAttached = false;
                    backend = detectPreferredBackend();
                    submitter.setBackend(backend);
                    if (!core.resetAfterRadioRestart()) {
                        rsp = smd::encodeErrorFrame(
                                smd::ErrCode::BUSY, req.slot, "radio_reset_in_progress");
                        break;
                    }
                    std::fprintf(stderr, "servicemoded: recycled radio generation=%llu\n",
                                 static_cast<unsigned long long>(shimCtx.radioGen));
                }
                auto st = core.getState();
                if (st == smd::SessionState::ACTIVE) {
                    rsp = smd::encodeErrorFrame(
                            smd::ErrCode::BUSY, req.slot, "session_already_active");
                    break;
                }
                if (st == smd::SessionState::COLD_START_REQUIRED) {
                    (void)core.acknowledgeColdStart(clientToken);
                } else if (st == smd::SessionState::UNVERIFIED_BLOCKED) {
                    // Recycle shim BEFORE reloading it below so OPEN_SESSION always
                    // runs with a freshly attached ISehBridge for req.slot.
                    recycleShim(submitter, shimCtx);
                    shimAttached = false;
                    (void)core.acknowledgeUnverifiedBlock(clientToken);
                }
                if (backend == smd::HalBackend::HIDL_SEH_RADIO_2X ||
                    backend == smd::HalBackend::AIDL_SEH_RADIO_BRIDGE) {
                    bool ok = submitter.ensureShimLoaded(
                            onShimRawResponse, onShimRadioDied, &shimCtx, shimCtx.radioGen,
                            true, onShimRawIndication) &&
                        submitter.attachResponses(static_cast<int32_t>(req.slot));
                    // Runtime HIDL -> AIDL fallback for transitional Android 17 ROMs where
                    // ISehBridge is declared/present but disabled while ISehRadioBridge is live.
                    if (!ok && backend == smd::HalBackend::HIDL_SEH_RADIO_2X && isLiveAidlBridgePresent()) {
                        std::string hidlErr = submitter.lastError();
                        std::fprintf(stderr, "servicemoded: HIDL failed (%s), falling back to AIDL ISehRadioBridge\n",
                                     hidlErr.c_str());
                        submitter.unloadShim();
                        backend = smd::HalBackend::AIDL_SEH_RADIO_BRIDGE;
                        submitter.setBackend(backend);
                        ok = submitter.ensureShimLoaded(
                                onShimRawResponse, onShimRadioDied, &shimCtx, shimCtx.radioGen,
                                true, onShimRawIndication) &&
                            submitter.attachResponses(static_cast<int32_t>(req.slot));
                    }
                    if (!ok) {
                        std::string err = submitter.lastError();
                        recycleShim(submitter, shimCtx);
                        std::fprintf(stderr, "servicemoded: shim setup failed: %s\n",
                                     err.c_str());
                        rsp = smd::encodeErrorFrame(
                                smd::ErrCode::INTERNAL, req.slot, err);
                        break;
                    }
                    std::fprintf(stderr, "servicemoded: %s shim attached slot=%u gen=%llu\n",
                                 smd::halBackendName(backend),
                                 req.slot, static_cast<unsigned long long>(shimCtx.radioGen));
                    shimAttached = true;
                }
                smd::SessionResult res = core.openSession(
                        clientToken,
                        static_cast<int32_t>(req.slot),
                        modeType,
                        subType);
                if (res.status == smd::SessionStatus::OK) {
                    activeGen = res.sessionGen;
                    // Enable indication forwarding only AFTER OPEN_SESSION's FRAME_EVENT
                    // is written, under the same writeMutex lock.
                    activateSlotAfterWrite = static_cast<int>(req.slot);
                    logFrameHeader("open_rsp", req.slot, res.payload);
                    rspHdr[0] = smd::kMagic;
                    rspHdr[1] = smd::kVersion;
                    rspHdr[2] = static_cast<uint8_t>(smd::MsgType::FRAME_EVENT);
                    rspHdr[3] = req.slot;
                    smd::writeLe32(rspHdr + 4, static_cast<uint32_t>(res.payload.size()));
                    rspBody = std::move(res.payload);
                    useVec = true;
                } else {
                    if (core.getState() != smd::SessionState::ACTIVE) {
                        activeGen = 0;
                        {
                            std::lock_guard<std::mutex> lock(shimCtx.writeMutex);
                            shimCtx.activeClientSlot = -1;
                        }
                        if (shimAttached) {
                            recycleShim(submitter, shimCtx);
                            shimAttached = false;
                        }
                    }
                    std::string msg = smd::sessionStatusName(res.status);
                    if (res.transportCode > 0) {
                        msg += ":code=" + std::to_string(res.transportCode);
                    }
                    if (!submitter.lastError().empty()) {
                        msg += ":" + submitter.lastError();
                    }
                    std::fprintf(stderr, "servicemoded: open failed slot=%u %s\n",
                                 req.slot, msg.c_str());
                    rsp = smd::encodeErrorFrame(
                            mapSessionStatusToWireError(res.status), req.slot, msg);
                }
                break;
            }
            case smd::MsgType::SEND_RAW: {
                if (activeGen == 0) {
                    rsp = smd::encodeErrorFrame(
                            smd::ErrCode::BAD_FRAME, req.slot, "no_active_session");
                    break;
                }
                auto snap = core.getSnapshot();
                if (snap.state == smd::SessionState::ACTIVE &&
                    snap.activeSlot != static_cast<int32_t>(req.slot)) {
                    rsp = smd::encodeErrorFrame(
                            smd::ErrCode::BAD_FRAME, req.slot, "slot_mismatch");
                    break;
                }
                smd::SessionResult res = core.sendRawFrame(clientToken, activeGen, req.payload);
                if (res.status == smd::SessionStatus::OK) {
                    logFrameHeader("raw_rsp", req.slot, res.payload);
                    rspHdr[0] = smd::kMagic;
                    rspHdr[1] = smd::kVersion;
                    rspHdr[2] = static_cast<uint8_t>(smd::MsgType::FRAME_EVENT);
                    rspHdr[3] = req.slot;
                    smd::writeLe32(rspHdr + 4, static_cast<uint32_t>(res.payload.size()));
                    rspBody = std::move(res.payload);
                    useVec = true;
                } else {
                    if (core.getState() != smd::SessionState::ACTIVE) {
                        activeGen = 0;
                        {
                            std::lock_guard<std::mutex> lock(shimCtx.writeMutex);
                            shimCtx.activeClientSlot = -1;
                        }
                        if (shimAttached) {
                            recycleShim(submitter, shimCtx);
                            shimAttached = false;
                        }
                    }
                    std::string msg = smd::sessionStatusName(res.status);
                    if (res.transportCode > 0) {
                        msg += ":code=" + std::to_string(res.transportCode);
                    }
                    if (!submitter.lastError().empty()) {
                        msg += ":" + submitter.lastError();
                    }
                    std::fprintf(stderr, "servicemoded: send_raw failed slot=%u %s\n",
                                 req.slot, msg.c_str());
                    rsp = smd::encodeErrorFrame(
                            mapSessionStatusToWireError(res.status), req.slot, msg);
                }
                break;
            }
            case smd::MsgType::CLOSE_SESSION: {
                bool localOnly = (!req.payload.empty() && req.payload[0] == 1);
                if (activeGen != 0) {
                    smd::SessionStatus st = smd::SessionStatus::OK;
                    if (localOnly) {
                        // Modem already sent "End service mode"; tear down locally without
                        // waiting 3.5s for a redundant EXIT reply or clearing radioDied_.
                        st = core.closeSessionLocal(clientToken, activeGen);
                        activeGen = 0;
                        {
                            std::lock_guard<std::mutex> lock(shimCtx.writeMutex);
                            shimCtx.activeClientSlot = -1;
                        }
                        recycleShim(submitter, shimCtx);
                        shimAttached = false;
                    } else {
                        st = core.closeSession(clientToken, activeGen);
                        activeGen = 0;
                        {
                            std::lock_guard<std::mutex> lock(shimCtx.writeMutex);
                            shimCtx.activeClientSlot = -1;
                        }
                        // On a confirmed EXIT reply (OK), unregister ISehBridge cleanly
                        // and reset session core so the next app open works immediately.
                        if (st == smd::SessionStatus::OK) {
                            recycleShim(submitter, shimCtx);
                            shimAttached = false;
                            (void)core.acknowledgeUnverifiedBlock(clientToken);
                        }
                    }
                    std::string body = std::string("{\"closed\":true,\"status\":\"") +
                                       smd::sessionStatusName(st) + "\",\"sessionState\":\"" +
                                       smd::sessionStateName(core.getState()) + "\"}";
                    rsp = smd::encodeJsonFrame(smd::MsgType::HELLO_RSP, smd::kSlotNone, body);
                } else {
                    std::string body = std::string("{\"closed\":true,\"status\":\"NO_ACTIVE_SESSION\",\"sessionState\":\"") +
                                       smd::sessionStateName(core.getState()) + "\"}";
                    rsp = smd::encodeJsonFrame(smd::MsgType::HELLO_RSP, smd::kSlotNone, body);
                }
                break;
            }
            default: {
                rsp = smd::encodeErrorFrame(
                        smd::ErrCode::BAD_FRAME, req.slot, "unknown_msg_type");
                break;
            }
        }

        {
            std::lock_guard<std::mutex> lock(shimCtx.writeMutex);
            bool ok = useVec
                    ? writeVecAll(fd, rspHdr, sizeof(rspHdr), rspBody.data(), rspBody.size())
                    : writeAll(fd, rsp.data(), rsp.size());
            if (!ok) {
                break;
            }
            if (activateSlotAfterWrite >= 0) {
                shimCtx.activeClientSlot = activateSlotAfterWrite;
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(shimCtx.writeMutex);
        shimCtx.activeClientFd = -1;
        shimCtx.activeClientSlot = -1;
    }

    if (activeGen != 0) {
        std::fprintf(stderr, "servicemoded: client disconnected during session gen=%lld (onClientDied teardown)\n",
                     static_cast<long long>(activeGen));
        core.onClientDied(clientToken);
        recycleShim(submitter, shimCtx);
        (void)core.acknowledgeUnverifiedBlock(clientToken);
    } else if (shimAttached) {
        recycleShim(submitter, shimCtx);
    }
    std::fprintf(stderr, "servicemoded: closed uid=%u pid=%d\n", peer.uid, peer.pid);
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    std::string sockPath = "/dev/servicemode_bridge/sock";
    std::string certFile = "/data/adb/modules/samsung_servicemode_bridge/allowed_certs.txt";
    bool probeOnly = false;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--socket" && i + 1 < argc) {
            sockPath = argv[++i];
        } else if (a == "--cert-file" && i + 1 < argc) {
            certFile = argv[++i];
        } else if (a == "--probe-once") {
            probeOnly = true;
        } else if (a == "--verbose") {
            gVerbose = true;
            setenv("SMD_VERBOSE", "1", 1);
        }
    }

    if (probeOnly) {
        smd::PeerAuthenticator auth(certFile);
        bool sockLabelOk = false;
        char labelBuf[128] = {};
        ssize_t ln = lgetxattr(sockPath.c_str(), "security.selinux", labelBuf, sizeof(labelBuf) - 1);
        if (ln > 0) {
            labelBuf[ln] = '\0';
            static const char kPrefix[] = "u:object_r:servicemode_bridge_socket:";
            sockLabelOk = (std::strncmp(labelBuf, kPrefix, sizeof(kPrefix) - 1) == 0);
        }
        std::printf("%s\n", smd::buildProbeJson(auth.hasPinnedCerts(), "COLD_START_REQUIRED", sockLabelOk).c_str());
        return 0;
    }

    struct sigaction sa {};
    sa.sa_handler = onSignal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;  // No SA_RESTART so poll() wakes cleanly on SIGINT/SIGTERM.
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    signal(SIGPIPE, SIG_IGN);

    auto slash = sockPath.rfind('/');
    if (slash != std::string::npos) {
        mkdir(sockPath.substr(0, slash).c_str(), 0755);
    }
    unlink(sockPath.c_str());

    int serverFd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (serverFd < 0) {
        std::perror("socket");
        return 2;
    }

    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    if (sockPath.size() >= sizeof(addr.sun_path)) {
        std::fprintf(stderr, "socket path too long: %s\n", sockPath.c_str());
        close(serverFd);
        return 2;
    }
    std::strncpy(addr.sun_path, sockPath.c_str(), sizeof(addr.sun_path) - 1);

    if (bind(serverFd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        std::perror("bind");
        close(serverFd);
        return 2;
    }
    {
        static const char kSockCtx[] = "u:object_r:servicemode_bridge_socket:s0";
        if (lsetxattr(sockPath.c_str(), "security.selinux", kSockCtx, sizeof(kSockCtx), 0) != 0) {
            std::perror("servicemoded: lsetxattr");
            gSocketLabelOk = false;
        } else {
            gSocketLabelOk = true;
        }
    }
    chmod(sockPath.c_str(), 0666);

    if (listen(serverFd, 4) != 0) {
        std::perror("listen");
        close(serverFd);
        unlink(sockPath.c_str());
        return 2;
    }

    smd::PeerAuthenticator auth(certFile);
    smd::SamsungOemFrameEncoder encoder;
    smd::MultiHalRawSubmitter submitter(detectPreferredBackend());
    smd::OemRawTransport rawTransport(submitter, encoder, smd::kDefaultRawTimeout, 1);
    smd::SocketClientDeathRegistry deathRegistry;
    smd::EngineeringSessionCore sessionCore(2, rawTransport, deathRegistry);
    ShimCallbackCtx shimCtx;
    shimCtx.transport = &rawTransport;
    shimCtx.core = &sessionCore;
    shimCtx.radioGen = 1;

    std::fprintf(stderr, "servicemoded: v0.2.0 listening on %s (certs=%s, hal=%s)\n",
                 sockPath.c_str(),
                 auth.hasPinnedCerts() ? "pinned" : "none",
                 smd::halBackendName(submitter.backend()));

    while (!gStop.load()) {
        struct pollfd pfd {};
        pfd.fd = serverFd;
        pfd.events = POLLIN;
        int prc = poll(&pfd, 1, 1000);
        if (prc <= 0) continue;

        int clientFd = accept4(serverFd, nullptr, nullptr, SOCK_CLOEXEC);
        if (clientFd < 0) {
            if (errno == EINTR) continue;
            std::perror("accept4");
            continue;
        }
        {
            struct timeval sndTo {};
            sndTo.tv_sec = 2;
            sndTo.tv_usec = 0;
            (void)setsockopt(clientFd, SOL_SOCKET, SO_SNDTIMEO, &sndTo, sizeof(sndTo));
        }

        smd::PeerInfo peer = auth.authenticate(clientFd);
        if (!peer.authorized) {
            auto err = smd::encodeErrorFrame(
                    smd::ErrCode::AUTH_DENIED, smd::kSlotNone,
                    "auth_denied:" + peer.reason);
            writeAll(clientFd, err.data(), err.size());
            close(clientFd);
            std::fprintf(stderr, "servicemoded: rejected uid=%u pid=%d reason=%s\n",
                         peer.uid, peer.pid, peer.reason.c_str());
            continue;
        }

        handleClient(clientFd, serverFd, auth, peer, sessionCore, submitter, shimCtx);
        close(clientFd);
    }

    close(serverFd);
    unlink(sockPath.c_str());
    return 0;
}
