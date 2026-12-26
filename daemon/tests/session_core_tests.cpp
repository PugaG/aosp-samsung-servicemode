#include "../src/EngineeringSessionCore.h"
#include "../src/OemRawTransport.h"
#include "../src/SamsungOemFrameEncoder.h"

#include <cassert>
#include <cstdio>
#include <vector>

namespace {

class MockSubmitter final : public smd::ISehRawSubmitter {
public:
    smd::OemRawTransport* transport = nullptr;
    smd::RawSubmitStatus nextStatus = smd::RawSubmitStatus::SUBMITTED;
    int32_t nextRadioError = 0;
    std::vector<uint8_t> nextReply{0x01, 0x02, 0x03};
    int lastSerial = 0;
    int callCount = 0;

    smd::RawSubmitStatus submitRaw(int32_t slotIndex,
                                   int32_t serial,
                                   const std::vector<uint8_t>&) override {
        ++callCount;
        lastSerial = serial;
        if (nextStatus != smd::RawSubmitStatus::SUBMITTED) {
            return nextStatus;
        }
        if (transport) {
            transport->onRawResponse(1, slotIndex, smd::RawResponseType::SOLICITED,
                                     serial, nextRadioError, nextReply, false);
        }
        return smd::RawSubmitStatus::SUBMITTED;
    }
};

class MockDeathRegistry final : public smd::IDeathRegistry {
public:
    smd::TokenId linked = smd::kInvalidToken;
    bool linkToken(smd::TokenId token) override {
        if (token == smd::kInvalidToken) return false;
        linked = token;
        return true;
    }
    void unlinkToken(smd::TokenId token) override {
        if (linked == token) linked = smd::kInvalidToken;
    }
};

}  // namespace

int main() {
    // 1. Frame encoder checks
    smd::SamsungOemFrameEncoder enc;
    std::vector<uint8_t> f;
    assert(enc.encodeOpen(0x04, 0x01, &f));
    assert(f.size() == 8 && f[0] == 0x01 && f[1] == 0x01 && f[4] == 0x04 && f[5] == 0x01 && f[6] == 0x23);
    assert(enc.encodeOpen(0x04, 0x04, &f));
    assert(f.size() == 8 && f[0] == 0x01 && f[1] == 0x01 && f[4] == 0x04 && f[5] == 0x04 && f[6] == 0x00);
    assert(enc.encodeClose(0x04, 0x01, &f));
    assert(f.size() == 6 && f[1] == 0x02 && f[4] == 0x04 && f[5] == 0x01);
    assert(enc.encodeClose(0x04, 0x04, &f));
    assert(f.size() == 6 && f[1] == 0x02 && f[4] == 0x04 && f[5] == 0x04);
    assert(!enc.encodeOpen(0x01, 0x01, &f));
    assert(enc.encodeRefresh(0x04, &f));
    assert(f.size() == 7 && f[6] == 0x01);
    assert(enc.encodeKey(0x04, 'Q', &f));
    assert(!enc.encodeKey(0x04, 'q', &f));
    std::printf("PASS: SamsungOemFrameEncoder\n");

    // 2. Reserved serials
    assert(smd::OemRawTransport::isReservedSerial(0x3232));
    assert(smd::OemRawTransport::isReservedSerial(0x3233));
    assert(smd::OemRawTransport::isReservedSerial(0x4242));
    assert(smd::OemRawTransport::isReservedSerial(0));
    assert(!smd::OemRawTransport::isReservedSerial(smd::kFirstEngineeringSerial));
    std::printf("PASS: Reserved serial guard\n");

    // 3. Default timeout == 3500 ms
    assert(smd::kDefaultRawTimeout.count() == 3500);
    std::printf("PASS: Default 3500ms timeout\n");

    // 4. Session lifecycle: COLD_START_REQUIRED -> IDLE -> ACTIVE -> CLOSE -> UNVERIFIED_BLOCKED
    MockSubmitter sub;
    MockDeathRegistry death;
    smd::OemRawTransport transport(sub, enc, std::chrono::milliseconds(200), 1);
    sub.transport = &transport;
    smd::EngineeringSessionCore core(2, transport, death);

    assert(core.getState() == smd::SessionState::COLD_START_REQUIRED);
    auto rBlocked = core.openSession(1, 0, 0x04, 0x01);
    assert(rBlocked.status == smd::SessionStatus::ERR_COLD_START_REQUIRED);
    assert(core.acknowledgeColdStart(1) == smd::SessionStatus::OK);
    assert(core.getState() == smd::SessionState::IDLE);

    auto rOpen = core.openSession(1, 0, 0x04, 0x01);
    assert(rOpen.status == smd::SessionStatus::OK);
    assert(rOpen.sessionGen == 1);
    assert(core.getState() == smd::SessionState::ACTIVE);
    assert(death.linked == 1);

    // Wrong owner rejected
    auto rWrong = core.sendKey(2, rOpen.sessionGen, '1');
    assert(rWrong.status == smd::SessionStatus::ERR_NOT_OWNER);

    // Valid raw frame
    auto rRaw = core.sendRawFrame(1, rOpen.sessionGen, {0x01, 0x03, 0x00, 0x07, 0x04, '1', 0x00});
    assert(rRaw.status == smd::SessionStatus::OK);
    assert(rRaw.payload.size() == 3);

    // Close latches UNVERIFIED_BLOCKED
    auto closeSt = core.closeSession(1, rOpen.sessionGen);
    assert(closeSt == smd::SessionStatus::OK);
    assert(core.getState() == smd::SessionState::UNVERIFIED_BLOCKED);
    assert(death.linked == smd::kInvalidToken);

    // Reopen blocked until acknowledged
    assert(core.openSession(1, 0, 0x04, 0x01).status == smd::SessionStatus::ERR_UNVERIFIED_BLOCKED);
    assert(core.acknowledgeUnverifiedBlock(1) == smd::SessionStatus::OK);
    assert(core.getState() == smd::SessionState::IDLE);
    std::printf("PASS: EngineeringSessionCore lifecycle & UNVERIFIED_BLOCKED latch\n");

    // 5. Client death triggers close + UNVERIFIED_BLOCKED
    auto rOpen2 = core.openSession(42, 0, 0x04, 0x01);
    assert(rOpen2.status == smd::SessionStatus::OK);
    int beforeCalls = sub.callCount;
    core.onClientDied(42);
    assert(sub.callCount == beforeCalls + 1);
    assert(core.getState() == smd::SessionState::UNVERIFIED_BLOCKED);
    assert(death.linked == smd::kInvalidToken);
    std::printf("PASS: Client death teardown hook\n");

    // 6. Local close unlinks token and returns to IDLE without sending EXIT
    assert(core.acknowledgeUnverifiedBlock(42) == smd::SessionStatus::OK);
    auto rOpen3 = core.openSession(99, 0, 0x04, 0x01);
    assert(rOpen3.status == smd::SessionStatus::OK);
    assert(death.linked == 99);
    int callsBeforeLocal = sub.callCount;
    assert(core.closeSessionLocal(99, rOpen3.sessionGen) == smd::SessionStatus::OK);
    assert(sub.callCount == callsBeforeLocal);
    assert(death.linked == smd::kInvalidToken);
    assert(core.getState() == smd::SessionState::IDLE);
    std::printf("PASS: closeSessionLocal teardown\n");

    // 7. SOLICITED_ACK_EXP (2) is accepted as a solicited response; SOLICITED_ACK (1) is ignored
    {
        struct AckMockSub final : public smd::ISehRawSubmitter {
            smd::OemRawTransport* t = nullptr;
            smd::RawResponseType typeToSend = smd::RawResponseType::SOLICITED_ACK_EXP;
            smd::RawSubmitStatus submitRaw(int32_t slotIndex, int32_t serial,
                                           const std::vector<uint8_t>&) override {
                if (t) {
                    t->onRawResponse(1, slotIndex, smd::RawResponseType::SOLICITED_ACK,
                                     serial, 0, {0x99}, false);
                    t->onRawResponse(1, slotIndex, typeToSend, serial, 0, {0x0A, 0x0B}, false);
                }
                return smd::RawSubmitStatus::SUBMITTED;
            }
        } ackSub;
        smd::OemRawTransport ackTransport(ackSub, enc, std::chrono::milliseconds(200), 1);
        ackSub.t = &ackTransport;
        auto resp = ackTransport.sendRawFrame(0, {0x01, 0x03, 0x00, 0x07, 0x04, '1', 0x00});
        assert(resp.status == smd::TransportStatus::OK);
        assert(resp.payload.size() == 2 && resp.payload[0] == 0x0A && resp.payload[1] == 0x0B);
    }
    std::printf("PASS: SOLICITED_ACK_EXP response matching\n");

    // 8. Non-local failure and timeout send a fire-and-forget EXIT without waiting for reply
    {
        struct ExitMockSub final : public smd::ISehRawSubmitter {
            smd::OemRawTransport* t = nullptr;
            int32_t nextRadioError = 0;
            bool dropReply = false;
            int exitCalls = 0;
            smd::RawSubmitStatus submitRaw(int32_t slotIndex, int32_t serial,
                                           const std::vector<uint8_t>& frame) override {
                if (frame.size() >= 2 && frame[0] == 0x01 && frame[1] == 0x02) {
                    ++exitCalls;
                    return smd::RawSubmitStatus::SUBMITTED;  // Intentionally no reply!
                }
                if (!dropReply && t) {
                    t->onRawResponse(1, slotIndex, smd::RawResponseType::SOLICITED,
                                     serial, nextRadioError, {0x01, 0x02}, false);
                }
                return smd::RawSubmitStatus::SUBMITTED;
            }
        } exitSub;
        smd::OemRawTransport exitTransport(exitSub, enc, std::chrono::milliseconds(50), 1);
        exitSub.t = &exitTransport;
        MockDeathRegistry exitDeath;
        smd::EngineeringSessionCore exitCore(2, exitTransport, exitDeath);

        // 8a. Rejected request (radioError != 0)
        assert(exitCore.acknowledgeColdStart(10) == smd::SessionStatus::OK);
        auto o1 = exitCore.openSession(10, 0, 0x04, 0x01);
        assert(o1.status == smd::SessionStatus::OK);
        exitSub.nextRadioError = 6;  // REQUEST_NOT_SUPPORTED
        auto f1 = exitCore.sendRawFrame(10, o1.sessionGen, {0x01, 0x03, 0x00, 0x07, 0x04, '1', 0x00});
        assert(f1.status == smd::SessionStatus::ERR_TRANSPORT_FAILED);
        assert(f1.transportCode == 6);
        assert(exitCore.getState() == smd::SessionState::UNVERIFIED_BLOCKED);
        assert(exitSub.exitCalls == 1);

        // 8b. Timeout (no reply)
        assert(exitCore.acknowledgeUnverifiedBlock(10) == smd::SessionStatus::OK);
        exitSub.nextRadioError = 0;
        auto o2 = exitCore.openSession(10, 0, 0x04, 0x01);
        assert(o2.status == smd::SessionStatus::OK);
        exitSub.dropReply = true;
        auto f2 = exitCore.sendRawFrame(10, o2.sessionGen, {0x01, 0x03, 0x00, 0x07, 0x04, '1', 0x00});
        assert(f2.status == smd::SessionStatus::ERR_TRANSPORT_TIMEOUT);
        assert(exitCore.getState() == smd::SessionState::UNVERIFIED_BLOCKED);
        assert(exitSub.exitCalls == 2);
    }
    std::printf("PASS: Best-effort fire-and-forget EXIT on failure and timeout\n");

    // 9. Explicit RIL rejection on a read-only refresh keeps session ACTIVE (for retry)
    {
        struct RefreshRejectSub final : public smd::ISehRawSubmitter {
            smd::OemRawTransport* t = nullptr;
            int32_t nextRadioError = 0;
            int exitCalls = 0;
            smd::RawSubmitStatus submitRaw(int32_t slotIndex, int32_t serial,
                                           const std::vector<uint8_t>& frame) override {
                if (frame.size() >= 2 && frame[0] == 0x01 && frame[1] == 0x02) {
                    ++exitCalls;
                    return smd::RawSubmitStatus::SUBMITTED;
                }
                if (t) {
                    t->onRawResponse(1, slotIndex, smd::RawResponseType::SOLICITED,
                                     serial, nextRadioError, {0x01, 0x02}, false);
                }
                return smd::RawSubmitStatus::SUBMITTED;
            }
        } rSub;
        smd::OemRawTransport rTransport(rSub, enc, std::chrono::milliseconds(50), 1);
        rSub.t = &rTransport;
        MockDeathRegistry rDeath;
        smd::EngineeringSessionCore rCore(2, rTransport, rDeath);
        assert(rCore.acknowledgeColdStart(20) == smd::SessionStatus::OK);
        auto ro = rCore.openSession(20, 0, 0x04, 0x01);
        assert(ro.status == smd::SessionStatus::OK);
        rSub.nextRadioError = 6;
        auto rr = rCore.sendRawFrame(20, ro.sessionGen,
                                     {0x01, 0x03, 0x00, 0x07, 0x04, 0x00, 0x01});
        assert(rr.status == smd::SessionStatus::ERR_REFRESH_REJECTED);
        assert(rr.transportCode == 6);
        assert(rCore.getState() == smd::SessionState::ACTIVE);
        assert(rSub.exitCalls == 0);
        // Subsequent refresh can succeed on retry!
        rSub.nextRadioError = 0;
        auto rr2 = rCore.sendRawFrame(20, ro.sessionGen,
                                      {0x01, 0x03, 0x00, 0x07, 0x04, 0x00, 0x01});
        assert(rr2.status == smd::SessionStatus::OK);
    }
    std::printf("PASS: Rejected refresh keeps session ACTIVE for retry\n");

    // 10. Slow OPEN_SESSION timeout sends a fire-and-forget EXIT without waiting
    {
        struct SlowOpenSub final : public smd::ISehRawSubmitter {
            int exitCalls = 0;
            smd::RawSubmitStatus submitRaw(int32_t, int32_t,
                                           const std::vector<uint8_t>& frame) override {
                if (frame.size() >= 2 && frame[0] == 0x01 && frame[1] == 0x02) {
                    ++exitCalls;
                }
                return smd::RawSubmitStatus::SUBMITTED;  // Never reply
            }
        } sSub;
        smd::OemRawTransport sTransport(sSub, enc, std::chrono::milliseconds(50), 1);
        MockDeathRegistry sDeath;
        smd::EngineeringSessionCore sCore(2, sTransport, sDeath);
        assert(sCore.acknowledgeColdStart(30) == smd::SessionStatus::OK);
        auto so = sCore.openSession(30, 0, 0x04, 0x01);
        assert(so.status == smd::SessionStatus::ERR_TRANSPORT_TIMEOUT);
        assert(sCore.getState() == smd::SessionState::UNVERIFIED_BLOCKED);
        assert(sSub.exitCalls == 1);
    }
    std::printf("PASS: Slow OPEN_SESSION timeout sends fire-and-forget EXIT\n");

    std::printf("ALL 10 DAEMON SESSION CORE TESTS PASSED\n");
    return 0;
}
