#include "HidlShimAbi.h"

#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_parcel.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>
#include <android/binder_status.h>

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Pure libbinder_ndk C-ABI shim for vendor.samsung.hardware.radio.bridge.ISehRadioBridge (V1).
// Zero libc++.so / libhidlbase.so dependency.
// Wire spec verified directly from vendor.samsung.hardware.radio.bridge-V1-ndk.so.

namespace {

constexpr const char* kAidlBridge =
        "vendor.samsung.hardware.radio.bridge.ISehRadioBridge";
constexpr const char* kAidlResponse =
        "vendor.samsung.hardware.radio.bridge.ISehRadioBridgeResponse";
constexpr const char* kAidlIndication =
        "vendor.samsung.hardware.radio.bridge.ISehRadioBridgeIndication";
constexpr const char* kAidlHash =
        "514415cdaf07e8758ca98947620cb76eb30f3b65";
constexpr size_t kAidlHashLen = 40;
constexpr int32_t kAidlVersion = 1;

constexpr uint32_t kTxSetResponseFunctions = 1;
constexpr uint32_t kTxSendRequestRaw = 2;
constexpr uint32_t kTxSendRequestRawResponse = 1;
constexpr uint32_t kTxHookRaw = 1;
constexpr uint32_t kTxGetInterfaceVersion = 0x00ffffffu;
constexpr uint32_t kTxGetInterfaceHash = 0x00fffffeu;

// Verified from vendor.samsung.hardware.radio.bridge-V1-ndk.so AIBinder_transact calls:
// both setResponseFunctions (tx 1) and sendRequestRaw (tx 2) use FLAG_ONEWAY | 0x10000000.
constexpr binder_flags_t kBridgeTxFlags = FLAG_ONEWAY | 0x10000000u;

constexpr size_t kMaxCallbackPayload = 8192;

struct CallbackUserData {
    int32_t slotIndex;
};

struct AidlState {
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    smd_raw_rsp_cb rspCb = nullptr;
    smd_raw_ind_cb indCb = nullptr;
    smd_radio_died_cb diedCb = nullptr;
    void* ctx = nullptr;
    uint64_t generation = 0;

    AIBinder_Class* bridgeClass = nullptr;
    AIBinder_Class* rspClass = nullptr;
    AIBinder_Class* indClass = nullptr;
    AIBinder_DeathRecipient* deathRecipient = nullptr;

    AIBinder* slots[2] = {nullptr, nullptr};
    AIBinder* responses[2] = {nullptr, nullptr};
    AIBinder* indications[2] = {nullptr, nullptr};
    bool registered[2] = {false, false};
    bool threadpoolStarted = false;
    bool initialized = false;
    bool verbose = false;
};

AidlState gState;
CallbackUserData gSlotData[2] = {{0}, {1}};

bool isVerboseLogging() {
    pthread_mutex_lock(&gState.mutex);
    bool v = gState.verbose;
    pthread_mutex_unlock(&gState.mutex);
    return v;
}

const char* slotServiceName(int32_t s) {
    if (s == 0) return "vendor.samsung.hardware.radio.bridge.ISehRadioBridge/slot1";
    if (s == 1) return "vendor.samsung.hardware.radio.bridge.ISehRadioBridge/slot2";
    return nullptr;
}

// Bounded byte-array allocator for AParcel_readByteArray (rejects len > kMaxCallbackPayload).
// libbinder_ndk passes length == -1 to represent a null byte array.
bool boundedByteAllocator(void* /*arrayData*/, int32_t length, void** outBuffer) {
    if (outBuffer == nullptr) return false;
    *outBuffer = nullptr;
    if (length == -1 || length == 0) return true;
    if (length < -1) return false;
    if (static_cast<size_t>(length) > kMaxCallbackPayload) return false;
    void* p = malloc(static_cast<size_t>(length));
    if (p == nullptr) return false;
    *outBuffer = p;
    return true;
}

binder_status_t handleMetaTransaction(transaction_code_t code, AParcel* out) {
    if (out == nullptr) return STATUS_BAD_VALUE;
    if (code == kTxGetInterfaceVersion) {
        binder_status_t st = AParcel_writeInt32(out, 0);
        if (st == STATUS_OK) st = AParcel_writeInt32(out, kAidlVersion);
        return st;
    }
    if (code == kTxGetInterfaceHash) {
        binder_status_t st = AParcel_writeInt32(out, 0);
        if (st == STATUS_OK) st = AParcel_writeString(out, kAidlHash, kAidlHashLen);
        return st;
    }
    return STATUS_UNKNOWN_TRANSACTION;
}

void* onCallbackCreate(void* args) {
    return args;
}

void onCallbackDestroy(void* /*userData*/) {
    // gSlotData is static; nothing to free.
}

binder_status_t onBridgeTransact(AIBinder*, transaction_code_t, const AParcel*, AParcel*) {
    return STATUS_UNKNOWN_TRANSACTION;
}

binder_status_t onResponseTransact(AIBinder* binder,
                                   transaction_code_t code,
                                   const AParcel* in,
                                   AParcel* out) {
    if (code == kTxGetInterfaceVersion || code == kTxGetInterfaceHash) {
        return handleMetaTransaction(code, out);
    }
    if (code != kTxSendRequestRawResponse || in == nullptr) {
        return STATUS_UNKNOWN_TRANSACTION;
    }

    auto* ud = static_cast<CallbackUserData*>(AIBinder_getUserData(binder));
    const int32_t defaultSlot = (ud != nullptr && (ud->slotIndex == 0 || ud->slotIndex == 1))
            ? ud->slotIndex : 0;

    // Layout: int32 nonNull -> SehRadioResponseInfo parcelable -> byte[] data -> int32 slotId
    int32_t nonNull = 0;
    if (AParcel_readInt32(in, &nonNull) != STATUS_OK || nonNull == 0) {
        return STATUS_BAD_VALUE;
    }
    int32_t startPos = AParcel_getDataPosition(in);
    int32_t pSize = 0;
    if (AParcel_readInt32(in, &pSize) != STATUS_OK || pSize < 4 ||
        startPos < 0 || pSize > (0x7fffffff - startPos)) {
        return STATUS_BAD_VALUE;
    }

    int32_t rspType = 0;
    int32_t serial = 0;
    int32_t radioError = 0;
    if (AParcel_getDataPosition(in) - startPos < pSize) {
        if (AParcel_readInt32(in, &rspType) != STATUS_OK) return STATUS_BAD_VALUE;
    }
    if (AParcel_getDataPosition(in) - startPos < pSize) {
        if (AParcel_readInt32(in, &serial) != STATUS_OK) return STATUS_BAD_VALUE;
    }
    if (AParcel_getDataPosition(in) - startPos < pSize) {
        if (AParcel_readInt32(in, &radioError) != STATUS_OK) return STATUS_BAD_VALUE;
    }
    if (AParcel_setDataPosition(in, startPos + pSize) != STATUS_OK) {
        return STATUS_BAD_VALUE;
    }

    int8_t* payload = nullptr;
    int32_t payloadLen = 0;
    // Pass arrayData = &payload so we receive the malloc'd buffer via setter.
    struct ReadBuf {
        int8_t* ptr = nullptr;
        int32_t len = 0;
    } rb;
    auto allocFn = [](void* data, int32_t length, int8_t** outBuffer) -> bool {
        auto* r = static_cast<ReadBuf*>(data);
        void* p = nullptr;
        if (!boundedByteAllocator(nullptr, length, &p)) return false;
        r->ptr = static_cast<int8_t*>(p);
        r->len = length;
        *outBuffer = r->ptr;
        return true;
    };
    if (AParcel_readByteArray(in, &rb, allocFn) != STATUS_OK) {
        free(rb.ptr);
        return STATUS_BAD_VALUE;
    }
    payload = rb.ptr;
    payloadLen = rb.len < 0 ? 0 : rb.len;

    int32_t slot = defaultSlot;
    if (AParcel_readInt32(in, &slot) != STATUS_OK || slot < 0 || slot > 1) {
        slot = defaultSlot;
    }

    if (isVerboseLogging()) {
        fprintf(stderr, "aidl_shim: rsp slot=%d type=%d serial=%d err=%d len=%d\n",
                slot, rspType, serial, radioError, payloadLen);
    }

    smd_raw_rsp_cb cb = nullptr;
    void* ctx = nullptr;
    uint64_t gen = 0;
    pthread_mutex_lock(&gState.mutex);
    cb = gState.rspCb;
    ctx = gState.ctx;
    gen = gState.generation;
    pthread_mutex_unlock(&gState.mutex);

    if (cb != nullptr) {
        cb(ctx, gen, slot, rspType, serial, radioError,
           payload, static_cast<size_t>(payloadLen));
    }
    free(payload);
    return STATUS_OK;
}

binder_status_t onIndicationTransact(AIBinder* binder,
                                     transaction_code_t code,
                                     const AParcel* in,
                                     AParcel* out) {
    if (code == kTxGetInterfaceVersion || code == kTxGetInterfaceHash) {
        return handleMetaTransaction(code, out);
    }
    if (code != kTxHookRaw || in == nullptr) {
        return STATUS_UNKNOWN_TRANSACTION;
    }

    auto* ud = static_cast<CallbackUserData*>(AIBinder_getUserData(binder));
    const int32_t defaultSlot = (ud != nullptr && (ud->slotIndex == 0 || ud->slotIndex == 1))
            ? ud->slotIndex : 0;

    int32_t indType = 0;
    if (AParcel_readInt32(in, &indType) != STATUS_OK) {
        return STATUS_BAD_VALUE;
    }

    struct ReadBuf {
        int8_t* ptr = nullptr;
        int32_t len = 0;
    } rb;
    auto allocFn = [](void* data, int32_t length, int8_t** outBuffer) -> bool {
        auto* r = static_cast<ReadBuf*>(data);
        void* p = nullptr;
        if (!boundedByteAllocator(nullptr, length, &p)) return false;
        r->ptr = static_cast<int8_t*>(p);
        r->len = length;
        *outBuffer = r->ptr;
        return true;
    };
    if (AParcel_readByteArray(in, &rb, allocFn) != STATUS_OK) {
        free(rb.ptr);
        return STATUS_BAD_VALUE;
    }
    int8_t* payload = rb.ptr;
    int32_t payloadLen = rb.len < 0 ? 0 : rb.len;

    int32_t slot = defaultSlot;
    if (AParcel_readInt32(in, &slot) != STATUS_OK || slot < 0 || slot > 1) {
        slot = defaultSlot;
    }

    if (isVerboseLogging()) {
        fprintf(stderr, "aidl_shim: ind slot=%d type=%d len=%d\n",
                slot, indType, payloadLen);
    }

    smd_raw_ind_cb cb = nullptr;
    void* ctx = nullptr;
    uint64_t gen = 0;
    pthread_mutex_lock(&gState.mutex);
    cb = gState.indCb;
    ctx = gState.ctx;
    gen = gState.generation;
    pthread_mutex_unlock(&gState.mutex);

    if (cb != nullptr) {
        cb(ctx, gen, slot, indType, payload, static_cast<size_t>(payloadLen));
    }
    free(payload);
    return STATUS_OK;
}

void onServiceDied(void* /*cookie*/) {
    fprintf(stderr, "aidl_shim: ISehRadioBridge died\n");
    smd_radio_died_cb cb = nullptr;
    void* ctx = nullptr;
    bool wasInit = false;
    AIBinder* deadSlots[2] = {nullptr, nullptr};
    AIBinder_DeathRecipient* recipient = nullptr;
    pthread_mutex_lock(&gState.mutex);
    wasInit = gState.initialized;
    gState.initialized = false;
    cb = gState.diedCb;
    ctx = gState.ctx;
    recipient = gState.deathRecipient;
    for (int i = 0; i < 2; ++i) {
        deadSlots[i] = gState.slots[i];
        gState.slots[i] = nullptr;
        gState.registered[i] = false;
    }
    pthread_mutex_unlock(&gState.mutex);
    for (int i = 0; i < 2; ++i) {
        if (deadSlots[i] != nullptr) {
            if (recipient != nullptr) {
                AIBinder_unlinkToDeath(deadSlots[i], recipient, nullptr);
            }
            AIBinder_decStrong(deadSlots[i]);
        }
    }
    if (wasInit && cb != nullptr) cb(ctx);
}

binder_status_t sendSetResponseFunctions(AIBinder* bridge, AIBinder* rsp, AIBinder* ind) {
    AParcel* in = nullptr;
    AParcel* out = nullptr;
    binder_status_t st = AIBinder_prepareTransaction(bridge, &in);
    if (st != STATUS_OK) return st;
    st = AParcel_writeStrongBinder(in, rsp);
    if (st == STATUS_OK) st = AParcel_writeStrongBinder(in, ind);
    if (st != STATUS_OK) {
        AParcel_delete(in);
        return st;
    }
    // AIBinder_transact takes ownership of `in` and deletes it; caller must delete `out`.
    st = AIBinder_transact(bridge, kTxSetResponseFunctions, &in, &out, kBridgeTxFlags);
    if (out != nullptr) AParcel_delete(out);
    return st;
}

}  // namespace

extern "C" {

__attribute__((visibility("default")))
int smd_aidl_init(smd_raw_rsp_cb rspCb,
                  smd_radio_died_cb diedCb,
                  void* ctx,
                  uint64_t generation) {
    pthread_mutex_lock(&gState.mutex);
    const char* vEnv = getenv("SMD_VERBOSE");
    gState.verbose = (vEnv != nullptr && vEnv[0] == '1');
    gState.rspCb = rspCb;
    gState.diedCb = diedCb;
    gState.ctx = ctx;
    gState.generation = generation;

    if (gState.bridgeClass == nullptr) {
        gState.bridgeClass = AIBinder_Class_define(
                kAidlBridge, onCallbackCreate, onCallbackDestroy, onBridgeTransact);
    }
    if (gState.rspClass == nullptr) {
        gState.rspClass = AIBinder_Class_define(
                kAidlResponse, onCallbackCreate, onCallbackDestroy, onResponseTransact);
    }
    if (gState.indClass == nullptr) {
        gState.indClass = AIBinder_Class_define(
                kAidlIndication, onCallbackCreate, onCallbackDestroy, onIndicationTransact);
    }
    if (gState.deathRecipient == nullptr) {
        gState.deathRecipient = AIBinder_DeathRecipient_new(onServiceDied);
    }

    for (int i = 0; i < 2; ++i) {
        if (gState.slots[i] != nullptr) {
            if (gState.deathRecipient != nullptr) {
                (void)AIBinder_unlinkToDeath(gState.slots[i], gState.deathRecipient, nullptr);
            }
            AIBinder_decStrong(gState.slots[i]);
            gState.slots[i] = nullptr;
        }
        gState.registered[i] = false;
    }

    int found = 0;
    for (int32_t s = 0; s < 2; ++s) {
        const char* svcName = slotServiceName(s);
        AIBinder* b = AServiceManager_checkService(svcName);
        if (b == nullptr) continue;
        if (!AIBinder_associateClass(b, gState.bridgeClass)) {
            fprintf(stderr, "aidl_shim: associateClass failed for %s\n", svcName);
            AIBinder_decStrong(b);
            continue;
        }
        if (gState.deathRecipient != nullptr) {
            (void)AIBinder_linkToDeath(b, gState.deathRecipient, nullptr);
        }
        gState.slots[s] = b;
        ++found;
        fprintf(stderr, "aidl_shim: found %s\n", svcName);
    }

    if (found == 0) {
        gState.initialized = false;
        pthread_mutex_unlock(&gState.mutex);
        return -1;
    }
    gState.initialized = true;
    pthread_mutex_unlock(&gState.mutex);
    return 0;
}

__attribute__((visibility("default")))
void smd_aidl_set_ind_cb(smd_raw_ind_cb indCb) {
    pthread_mutex_lock(&gState.mutex);
    gState.indCb = indCb;
    pthread_mutex_unlock(&gState.mutex);
}

__attribute__((visibility("default")))
int smd_aidl_attach_responses(int32_t slotIndex) {
    if (slotIndex < 0 || slotIndex > 1) return -1;

    AIBinder* bridge = nullptr;
    AIBinder* rsp = nullptr;
    AIBinder* ind = nullptr;
    pthread_mutex_lock(&gState.mutex);
    if (!gState.initialized || gState.slots[slotIndex] == nullptr) {
        pthread_mutex_unlock(&gState.mutex);
        return -1;
    }
    if (gState.registered[slotIndex]) {
        pthread_mutex_unlock(&gState.mutex);
        return 0;
    }
    if (!gState.threadpoolStarted) {
        ABinderProcess_setThreadPoolMaxThreadCount(2);
        ABinderProcess_startThreadPool();
        gState.threadpoolStarted = true;
        fprintf(stderr, "aidl_shim: NDK binder threadpool started\n");
    }
    if (gState.responses[slotIndex] == nullptr) {
        AIBinder* b = AIBinder_new(gState.rspClass, &gSlotData[slotIndex]);
        if (b != nullptr) AIBinder_markVintfStability(b);
        gState.responses[slotIndex] = b;
    }
    if (gState.indications[slotIndex] == nullptr) {
        AIBinder* b = AIBinder_new(gState.indClass, &gSlotData[slotIndex]);
        if (b != nullptr) AIBinder_markVintfStability(b);
        gState.indications[slotIndex] = b;
    }
    bridge = gState.slots[slotIndex];
    rsp = gState.responses[slotIndex];
    ind = gState.indications[slotIndex];
    AIBinder_incStrong(bridge);
    if (rsp != nullptr) AIBinder_incStrong(rsp);
    if (ind != nullptr) AIBinder_incStrong(ind);
    pthread_mutex_unlock(&gState.mutex);

    binder_status_t st = (rsp != nullptr && ind != nullptr)
            ? sendSetResponseFunctions(bridge, rsp, ind)
            : STATUS_NO_MEMORY;
    if (rsp != nullptr) AIBinder_decStrong(rsp);
    if (ind != nullptr) AIBinder_decStrong(ind);

    fprintf(stderr, "aidl_shim: setResponseFunctions(slot=%d) st=%d\n", slotIndex, st);
    if (st != STATUS_OK) {
        AIBinder_decStrong(bridge);
        return -2;
    }

    int rc = -2;
    pthread_mutex_lock(&gState.mutex);
    if (gState.initialized && gState.slots[slotIndex] == bridge) {
        gState.registered[slotIndex] = true;
        rc = 0;
    }
    pthread_mutex_unlock(&gState.mutex);
    AIBinder_decStrong(bridge);
    return rc;
}

__attribute__((visibility("default")))
int smd_aidl_submit_raw(int32_t slotIndex,
                        int32_t serial,
                        const uint8_t* frame,
                        size_t len) {
    if (slotIndex < 0 || slotIndex > 1 || serial <= 0 ||
        frame == nullptr || len == 0 || len > kMaxCallbackPayload) {
        return -1;
    }

    AIBinder* bridge = nullptr;
    pthread_mutex_lock(&gState.mutex);
    if (!gState.initialized || !gState.registered[slotIndex] || gState.slots[slotIndex] == nullptr) {
        pthread_mutex_unlock(&gState.mutex);
        return -1;
    }
    bridge = gState.slots[slotIndex];
    AIBinder_incStrong(bridge);
    pthread_mutex_unlock(&gState.mutex);

    AParcel* in = nullptr;
    AParcel* out = nullptr;
    binder_status_t st = AIBinder_prepareTransaction(bridge, &in);
    if (st == STATUS_OK) st = AParcel_writeInt32(in, serial);
    if (st == STATUS_OK) {
        st = AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(frame),
                                    static_cast<int32_t>(len));
    }
    if (st == STATUS_OK) st = AParcel_writeInt32(in, slotIndex);
    if (st == STATUS_OK) {
        // AIBinder_transact takes ownership of `in`; caller must delete `out`.
        st = AIBinder_transact(bridge, kTxSendRequestRaw, &in, &out, kBridgeTxFlags);
        if (out != nullptr) AParcel_delete(out);
    } else if (in != nullptr) {
        AParcel_delete(in);
    }
    AIBinder_decStrong(bridge);

    if (isVerboseLogging() || st != STATUS_OK) {
        fprintf(stderr, "aidl_shim: sendRequestRaw(slot=%d, serial=%d, len=%zu) st=%d\n",
                slotIndex, serial, len, st);
    }
    return (st == STATUS_OK) ? 0 : -2;
}

__attribute__((visibility("default")))
void smd_aidl_shutdown(void) {
    for (int32_t s = 0; s < 2; ++s) {
        AIBinder* bridge = nullptr;
        AIBinder* rsp = nullptr;
        AIBinder* ind = nullptr;
        AIBinder_DeathRecipient* dr = nullptr;
        bool wasReg = false;
        pthread_mutex_lock(&gState.mutex);
        bridge = gState.slots[s];
        rsp = gState.responses[s];
        ind = gState.indications[s];
        dr = gState.deathRecipient;
        wasReg = gState.registered[s];
        gState.slots[s] = nullptr;
        gState.responses[s] = nullptr;
        gState.indications[s] = nullptr;
        gState.registered[s] = false;
        pthread_mutex_unlock(&gState.mutex);

        if (bridge != nullptr) {
            if (dr != nullptr) {
                (void)AIBinder_unlinkToDeath(bridge, dr, nullptr);
            }
            if (wasReg) {
                binder_status_t st = sendSetResponseFunctions(bridge, nullptr, nullptr);
                fprintf(stderr, "aidl_shim: unregister(slot=%d) st=%d\n", s, st);
            }
            AIBinder_decStrong(bridge);
        }
        if (rsp != nullptr) AIBinder_decStrong(rsp);
        if (ind != nullptr) AIBinder_decStrong(ind);
    }
    pthread_mutex_lock(&gState.mutex);
    gState.rspCb = nullptr;
    gState.indCb = nullptr;
    gState.diedCb = nullptr;
    gState.ctx = nullptr;
    gState.generation = 0;
    gState.initialized = false;
    pthread_mutex_unlock(&gState.mutex);
}

}  // extern "C"
