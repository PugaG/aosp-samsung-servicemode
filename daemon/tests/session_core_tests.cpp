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

    std::printf("ALL 7 DAEMON SESSION CORE TESTS PASSED\n");
    return 0;
}
