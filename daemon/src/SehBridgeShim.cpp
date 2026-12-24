#include "HidlShimAbi.h"

#include <android/hidl/manager/1.0/IServiceManager.h>
#include <hidl/HidlSupport.h>
#include <hidl/HidlTransportSupport.h>
#include <hwbinder/IBinder.h>
#include <hwbinder/Parcel.h>
#include <hwbinder/ProcessState.h>
#include <utils/RefBase.h>
#include <utils/StrongPointer.h>

#include <unistd.h>

#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using ::android::sp;
using ::android::status_t;
using ::android::wp;
using ::android::hardware::BHwBinder;
using ::android::hardware::IBinder;
using ::android::hardware::Parcel;
using ::android::hardware::ProcessState;
using ::android::hardware::hidl_death_recipient;
using ::android::hardware::hidl_handle;
using ::android::hardware::hidl_string;
using ::android::hardware::hidl_vec;
using ::android::hidl::base::V1_0::IBase;
using ::android::hidl::manager::V1_0::IServiceManager;

static constexpr const char* kBridge = "vendor.samsung.hardware.radio.bridge@2.0::ISehBridge";
static constexpr const char* kResponse = "vendor.samsung.hardware.radio.bridge@2.0::ISehBridgeResponse";
static constexpr const char* kIndication = "vendor.samsung.hardware.radio.bridge@2.0::ISehBridgeIndication";
static constexpr const char* kBase = "android.hidl.base@1.0::IBase";

static constexpr uint32_t kTxInterfaceChain = 256067662u;
static constexpr uint32_t kTxInterfaceDescriptor = 256136003u;
static constexpr uint32_t kTxPing = 256921159u;
static constexpr uint32_t kTxGetDebugInfo = 257049926u;
static constexpr size_t kMaxCallbackPayload = 8192;

struct BridgeState {
    std::mutex mutex;
    smd_raw_rsp_cb rspCb = nullptr;
    smd_raw_ind_cb indCb = nullptr;
    smd_radio_died_cb diedCb = nullptr;
    void* ctx = nullptr;
    uint64_t generation = 0;
    sp<IBase> baseServices[2];
    sp<IBinder> slots[2];
    sp<BHwBinder> responses[2];
    sp<BHwBinder> indications[2];
    bool registered[2] = {false, false};
    bool processStateInitialized = false;
    bool threadpoolConfigured = false;
    bool initialized = false;
};

BridgeState gBridge;

bool isVerboseLogging() {
    static const bool verbose = []() {
        const char* v = std::getenv("SMD_VERBOSE");
        return v != nullptr && v[0] == '1';
    }();
    return verbose;
}

void dispatchRawResponse(int32_t slotIndex,
                         int32_t responseType,
                         int32_t serial,
                         int32_t radioError,
                         const int8_t* data,
                         size_t length) {
    smd_raw_rsp_cb cb = nullptr;
    void* ctx = nullptr;
    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(gBridge.mutex);
        cb = gBridge.rspCb;
        ctx = gBridge.ctx;
        gen = gBridge.generation;
    }
    if (cb != nullptr) {
        cb(ctx, gen, slotIndex, responseType, serial, radioError, data, length);
    }
}

void dispatchRawIndication(int32_t slotIndex,
                           int32_t indicationType,
                           const int8_t* data,
                           size_t length) {
    smd_raw_ind_cb cb = nullptr;
    void* ctx = nullptr;
    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(gBridge.mutex);
        cb = gBridge.indCb;
        ctx = gBridge.ctx;
        gen = gBridge.generation;
    }
    if (cb != nullptr) {
        cb(ctx, gen, slotIndex, indicationType, data, length);
    }
}

bool readInt8Vec(const Parcel& data, const int8_t** outPtr, size_t* outLen) {
    *outPtr = nullptr;
    *outLen = 0;
    const hidl_vec<int8_t>* vecPtr = nullptr;
    size_t parent = 0;
    status_t st = data.readBuffer(sizeof(hidl_vec<int8_t>), &parent,
                                  reinterpret_cast<const void**>(&vecPtr));
    if (st != 0 || vecPtr == nullptr) return false;
    const size_t sz = vecPtr->size();
    if (sz > kMaxCallbackPayload) return false;
    const void* bufPtr = nullptr;
    st = data.readNullableEmbeddedBuffer(sz, nullptr, parent,
                                         0 /* offset of mBuffer in hidl_vec */,
                                         &bufPtr);
    if (st != 0) return false;
    if (sz == 0) return true;
    if (bufPtr == nullptr) return false;
    *outPtr = static_cast<const int8_t*>(bufPtr);
    *outLen = sz;
    return true;
}

class BridgeCallback final : public BHwBinder {
public:
    BridgeCallback(const char* descriptor, int32_t slotIndex, bool isResponse)
        : descriptor_(descriptor), slotIndex_(slotIndex), isResponse_(isResponse) {}

protected:
    status_t onTransact(uint32_t code,
                        const Parcel& data,
                        Parcel* reply,
                        uint32_t flags,
                        TransactCallback callback) override {
        const bool oneway = (flags & IBinder::FLAG_ONEWAY) != 0;
        if (code == 1 && oneway) {
            if (!data.enforceInterface(descriptor_)) return ::android::BAD_TYPE;
            if (isResponse_) {
                const uint8_t* info = nullptr;
                size_t parent = 0;
                if (data.readBuffer(12, &parent, reinterpret_cast<const void**>(&info)) != 0 ||
                    info == nullptr) {
                    return ::android::BAD_VALUE;
                }
                int32_t rspType = 0, serial = 0, err = 0;
                std::memcpy(&rspType, info + 0, 4);
                std::memcpy(&serial, info + 4, 4);
                std::memcpy(&err, info + 8, 4);
                const int8_t* payloadPtr = nullptr;
                size_t payloadLen = 0;
                if (!readInt8Vec(data, &payloadPtr, &payloadLen)) return ::android::BAD_VALUE;
                int32_t slot = slotIndex_;
                if (data.readInt32(&slot) != 0 || slot < 0 || slot > 1) {
                    slot = slotIndex_;
                }
                if (isVerboseLogging()) {
                    std::fprintf(stderr,
                                 "bridge_shim: rsp slot=%d type=%d serial=%d err=%d len=%zu\n",
                                 slot, rspType, serial, err, payloadLen);
                }
                dispatchRawResponse(slot, rspType, serial, err, payloadPtr, payloadLen);
            } else {
                int32_t indType = 0;
                (void)data.readInt32(&indType);
                const int8_t* payloadPtr = nullptr;
                size_t payloadLen = 0;
                if (!readInt8Vec(data, &payloadPtr, &payloadLen)) return ::android::BAD_VALUE;
                int32_t slot = slotIndex_;
                if (data.readInt32(&slot) != 0 || slot < 0 || slot > 1) {
                    slot = slotIndex_;
                }
                if (isVerboseLogging()) {
                    std::fprintf(stderr,
                                 "bridge_shim: ind slot=%d type=%d len=%zu\n",
                                 slot, indType, payloadLen);
                }
                dispatchRawIndication(slot, indType, payloadPtr, payloadLen);
            }
            return 0;
        }
        if (!isResponse_ && code == 3 && oneway) return 0;
        if (oneway || reply == nullptr) return 0;

        if (!isResponse_ && code == 2) {
            if (!data.enforceInterface(descriptor_)) return ::android::BAD_TYPE;
            reply->writeInt32(0);
            hidl_handle empty;
            size_t parent = 0;
            (void)reply->writeBuffer(&empty, sizeof(empty), &parent);
            if (callback) callback(*reply);
            return 0;
        }

        if (!data.enforceInterface(kBase)) return ::android::BAD_TYPE;
        switch (code) {
            case kTxInterfaceChain: {
                reply->writeInt32(0);
                hidl_vec<hidl_string> chain(2);
                chain[0] = descriptor_;
                chain[1] = kBase;
                size_t parent = 0;
                (void)reply->writeBuffer(&chain, sizeof(chain), &parent);
                size_t vecChild = 0;
                (void)reply->writeEmbeddedBuffer(
                        chain.data(),
                        chain.size() * sizeof(hidl_string),
                        &vecChild,
                        parent,
                        0 /* offset of mBuffer in hidl_vec */);
                for (size_t i = 0; i < chain.size(); ++i) {
                    size_t strChild = 0;
                    (void)reply->writeEmbeddedBuffer(
                            chain[i].c_str(),
                            chain[i].size() + 1,
                            &strChild,
                            vecChild,
                            i * sizeof(hidl_string));
                }
                break;
            }
            case kTxInterfaceDescriptor: {
                reply->writeInt32(0);
                hidl_string desc(descriptor_);
                size_t parent = 0;
                (void)reply->writeBuffer(&desc, sizeof(desc), &parent);
                size_t child = 0;
                (void)reply->writeEmbeddedBuffer(desc.c_str(), desc.size() + 1, &child, parent, 0);
                break;
            }
            case kTxPing: {
                reply->writeInt32(0);
                break;
            }
            case kTxGetDebugInfo: {
                uint8_t dbg[24] = {};
                int32_t pid = static_cast<int32_t>(getpid());
                std::memcpy(dbg + 0, &pid, 4);
                reply->writeInt32(0);
                size_t parent = 0;
                (void)reply->writeBuffer(dbg, sizeof(dbg), &parent);
                break;
            }
            default:
                reply->writeInt32(static_cast<int32_t>(0x80000000u));
                break;
        }
        if (callback) callback(*reply);
        return 0;
    }

private:
    const char* descriptor_;
    int32_t slotIndex_;
    bool isResponse_;
};

class BridgeDeathRecipient final : public hidl_death_recipient {
public:
    void serviceDied(uint64_t cookie, const wp<IBase>&) override {
        std::fprintf(stderr, "bridge_shim: serviceDied cookie=%llu\n",
                     static_cast<unsigned long long>(cookie));
        smd_radio_died_cb cb = nullptr;
        void* ctx = nullptr;
        bool wasInit = false;
        sp<IBase> deadBase[2];
        sp<IBinder> deadSlots[2];
        {
            std::lock_guard<std::mutex> lock(gBridge.mutex);
            wasInit = gBridge.initialized;
            gBridge.initialized = false;
            cb = gBridge.diedCb;
            ctx = gBridge.ctx;
            for (int i = 0; i < 2; ++i) {
                deadBase[i] = std::move(gBridge.baseServices[i]);
                deadSlots[i] = std::move(gBridge.slots[i]);
                gBridge.baseServices[i] = nullptr;
                gBridge.slots[i] = nullptr;
                gBridge.registered[i] = false;
            }
        }
        // deadBase/deadSlots are released here outside gBridge.mutex.
        if (wasInit && cb != nullptr) cb(ctx);
    }
};

sp<BridgeDeathRecipient> gDeathRecipient;

status_t setBridgeCallbacks(const sp<IBinder>& bridge,
                            const sp<IBinder>& rsp,
                            const sp<IBinder>& ind) {
    Parcel req, reply;
    req.writeInterfaceToken(kBridge);
    req.writeStrongBinder(rsp);
    req.writeStrongBinder(ind);
    status_t st = bridge->transact(1, req, &reply, 0);
    if (st != 0) return st;
    int32_t err = 0;
    if (reply.readInt32(&err) != 0) return ::android::BAD_VALUE;
    return err;
}

const char* slotName(int32_t s) {
    return (s == 0) ? "slot1" : (s == 1 ? "slot2" : nullptr);
}

}  // namespace

extern "C" {

__attribute__((visibility("default")))
int smd_hidl_init(smd_raw_rsp_cb rspCb,
                  smd_radio_died_cb diedCb,
                  void* ctx,
                  uint64_t generation) {
    std::lock_guard<std::mutex> lock(gBridge.mutex);
    gBridge.rspCb = rspCb;
    gBridge.diedCb = diedCb;
    gBridge.ctx = ctx;
    gBridge.generation = generation;
    for (int i = 0; i < 2; ++i) {
        if (gBridge.baseServices[i] != nullptr && gDeathRecipient != nullptr) {
            (void)gBridge.baseServices[i]->unlinkToDeath(gDeathRecipient);
        }
        gBridge.baseServices[i] = nullptr;
        gBridge.slots[i] = nullptr;
        gBridge.registered[i] = false;
    }

    if (!gBridge.processStateInitialized) {
        auto ps = ProcessState::initWithMmapSize(2 * 1024 * 1024);
        std::fprintf(stderr, "bridge_shim: hwbinder mmapSize=%zu\n", ps ? ps->getMmapSize() : 0);
        gBridge.processStateInitialized = true;
    }

    if (gDeathRecipient == nullptr) {
        gDeathRecipient = new BridgeDeathRecipient();
    }

    sp<IServiceManager> sm = IServiceManager::getService();
    if (sm == nullptr) {
        std::fprintf(stderr, "bridge_shim: hwservicemanager unavailable\n");
        gBridge.initialized = false;
        return -1;
    }

    int found = 0;
    for (int32_t s = 0; s < 2; ++s) {
        sp<IBase> svc = sm->get(kBridge, slotName(s));
        if (svc == nullptr) continue;
        sp<IBinder> b = ::android::hardware::toBinder(svc);
        if (b == nullptr) continue;
        gBridge.baseServices[s] = svc;
        gBridge.slots[s] = b;
        (void)svc->linkToDeath(gDeathRecipient, static_cast<uint64_t>(s));
        ++found;
        std::fprintf(stderr, "bridge_shim: found %s/%s\n", kBridge, slotName(s));
    }

    gBridge.initialized = (found > 0);
    return gBridge.initialized ? 0 : -1;
}

__attribute__((visibility("default")))
int smd_hidl_attach_responses(int32_t slotIndex) {
    if (slotIndex < 0 || slotIndex > 1) return -1;
    sp<IBinder> bridge;
    sp<BHwBinder> rsp;
    sp<BHwBinder> ind;
    {
        std::lock_guard<std::mutex> lock(gBridge.mutex);
        if (!gBridge.initialized || gBridge.slots[slotIndex] == nullptr) return -1;
        if (gBridge.registered[slotIndex]) {
            return 0;  // Idempotent: already registered for this slot.
        }
        if (!gBridge.threadpoolConfigured) {
            static std::mutex readyMtx;
            static std::condition_variable readyCv;
            static bool ready = false;
            ::android::hardware::configureRpcThreadpool(2, false);
            std::thread([]() {
                {
                    std::lock_guard<std::mutex> lk(readyMtx);
                    ready = true;
                    readyCv.notify_one();
                }
                std::fprintf(stderr, "bridge_shim: hwbinder RPC thread started\n");
                ::android::hardware::joinRpcThreadpool();
            }).detach();
            std::unique_lock<std::mutex> lk(readyMtx);
            readyCv.wait(lk, []() { return ready; });
            gBridge.threadpoolConfigured = true;
        }
        if (gBridge.responses[slotIndex] == nullptr) {
            gBridge.responses[slotIndex] = new BridgeCallback(kResponse, slotIndex, true);
        }
        if (gBridge.indications[slotIndex] == nullptr) {
            gBridge.indications[slotIndex] = new BridgeCallback(kIndication, slotIndex, false);
        }
        bridge = gBridge.slots[slotIndex];
        rsp = gBridge.responses[slotIndex];
        ind = gBridge.indications[slotIndex];
    }

    status_t st = setBridgeCallbacks(bridge, rsp, ind);
    std::fprintf(stderr, "bridge_shim: setResponseFunctions(slot=%d) st=%d\n", slotIndex, st);
    if (st != 0) return -2;

    std::lock_guard<std::mutex> lock(gBridge.mutex);
    if (gBridge.initialized && gBridge.slots[slotIndex] == bridge) {
        gBridge.registered[slotIndex] = true;
        return 0;
    }
    return -2;
}

__attribute__((visibility("default")))
int smd_hidl_submit_raw(int32_t slotIndex,
                        int32_t serial,
                        const uint8_t* frame,
                        size_t len) {
    if (slotIndex < 0 || slotIndex > 1 || serial <= 0 || frame == nullptr || len == 0 || len > kMaxCallbackPayload) {
        return -1;
    }

    sp<IBinder> bridge;
    {
        std::lock_guard<std::mutex> lock(gBridge.mutex);
        if (!gBridge.initialized || !gBridge.registered[slotIndex]) return -1;
        bridge = gBridge.slots[slotIndex];
    }
    if (bridge == nullptr) return -1;

    Parcel req, reply;
    req.writeInterfaceToken(kBridge);
    req.writeInt32(serial);

    hidl_vec<int8_t> vec;
    vec.setToExternal(reinterpret_cast<int8_t*>(const_cast<uint8_t*>(frame)), len);
    size_t parent = 0;
    status_t st = req.writeBuffer(&vec, sizeof(vec), &parent);
    if (st == 0 && len > 0) {
        size_t child = 0;
        st = req.writeEmbeddedBuffer(vec.data(), len, &child, parent, 0);
    }
    if (st == 0) {
        st = req.writeInt32(slotIndex);
    }
    if (st == 0) {
        st = bridge->transact(2, req, &reply, IBinder::FLAG_ONEWAY);
    }
    if (isVerboseLogging() || st != 0) {
        std::fprintf(stderr, "bridge_shim: sendRequestRaw(slot=%d, serial=%d, len=%zu) st=%d\n",
                     slotIndex, serial, len, st);
    }
    return (st == 0) ? 0 : -2;
}

__attribute__((visibility("default")))
void smd_hidl_set_ind_cb(smd_raw_ind_cb indCb) {
    std::lock_guard<std::mutex> lock(gBridge.mutex);
    gBridge.indCb = indCb;
}

__attribute__((visibility("default")))
void smd_hidl_shutdown(void) {
    for (int32_t s = 0; s < 2; ++s) {
        sp<IBase> baseSvc;
        sp<IBinder> bridge;
        bool wasReg = false;
        {
            std::lock_guard<std::mutex> lock(gBridge.mutex);
            baseSvc = gBridge.baseServices[s];
            bridge = gBridge.slots[s];
            wasReg = gBridge.registered[s];
            gBridge.registered[s] = false;
            gBridge.baseServices[s] = nullptr;
            gBridge.slots[s] = nullptr;
            gBridge.responses[s] = nullptr;
            gBridge.indications[s] = nullptr;
        }
        if (baseSvc != nullptr && gDeathRecipient != nullptr) {
            (void)baseSvc->unlinkToDeath(gDeathRecipient);
        }
        if (bridge != nullptr && wasReg) {
            status_t st = setBridgeCallbacks(bridge, nullptr, nullptr);
            std::fprintf(stderr, "bridge_shim: unregister(slot=%d) st=%d\n", s, st);
        }
    }
    std::lock_guard<std::mutex> lock(gBridge.mutex);
    gBridge.rspCb = nullptr;
    gBridge.indCb = nullptr;
    gBridge.diedCb = nullptr;
    gBridge.ctx = nullptr;
    gBridge.generation = 0;
    gBridge.initialized = false;
}

}  // extern "C"
