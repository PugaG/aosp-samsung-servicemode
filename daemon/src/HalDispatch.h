#pragma once

#include "HalProbe.h"
#include "HidlShimAbi.h"
#include "OemRawTransport.h"

#include <dlfcn.h>
#include <sys/stat.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace smd {

inline constexpr const char* kDefaultHidlShimPath =
        "/data/adb/modules/samsung_servicemode_bridge/lib64/libservicemode_hidl_shim.so";
inline constexpr const char* kDefaultAidlShimPath =
        "/data/adb/modules/samsung_servicemode_bridge/lib64/libservicemode_aidl_shim.so";

enum class HalBackend {
    NONE = 0,
    HIDL_SEH_RADIO_2X = 1,
    AIDL_SEH_RADIO_NETWORK = 2,
    AIDL_SEH_RADIO_BRIDGE = 3,
};

inline const char* halBackendName(HalBackend b) {
    switch (b) {
        case HalBackend::NONE: return "none";
        case HalBackend::HIDL_SEH_RADIO_2X: return "hidl";
        case HalBackend::AIDL_SEH_RADIO_NETWORK:
        case HalBackend::AIDL_SEH_RADIO_BRIDGE: return "aidl";
    }
    return "none";
}

struct OwnerCheckResult {
    bool conflict = false;
    std::string ownerPid;
};

// Fail-closed ownership guard: if sehradiomanager owns ISehRadio/ISehBridge
// callbacks, servicemoded MUST refuse to hijack or load the live shim.
inline OwnerCheckResult checkRadioOwnerConflict() {
    std::string mgrPid = scanOwnerPids().mgrPid;
    if (!mgrPid.empty()) {
        return {true, mgrPid};
    }
    return {false, ""};
}

inline bool fileExists(const char* path) {
    struct stat st {};
    return path != nullptr && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

// Standalone-safe multi-HAL submitter supporting both dlopen()'d
// HIDL ISehBridge@2.0 and AIDL ISehRadioBridge V1 shims.
// servicemoded itself stays statically linked against libc++/libc++abi with
// only libc/libm/libdl in DT_NEEDED.
class MultiHalRawSubmitter final : public ISehRawSubmitter {
public:
    explicit MultiHalRawSubmitter(HalBackend preferred = HalBackend::NONE,
                                  const char* hidlShimPath = kDefaultHidlShimPath,
                                  const char* aidlShimPath = kDefaultAidlShimPath)
        : backend_(preferred),
          hidlShimPath_(hidlShimPath ? hidlShimPath : kDefaultHidlShimPath),
          aidlShimPath_(aidlShimPath ? aidlShimPath : kDefaultAidlShimPath) {}

    ~MultiHalRawSubmitter() override {
        unloadShim();
    }

    void setBackend(HalBackend b) { backend_ = b; }
    HalBackend backend() const { return backend_; }
    const std::string& lastError() const { return lastError_; }
    bool isShimLoaded() const {
        return activeOps_.initialized && activeOps_.attachFn != nullptr && activeOps_.submitFn != nullptr;
    }

    bool ensureShimLoaded(smd_raw_rsp_cb rspCb,
                          smd_radio_died_cb diedCb,
                          void* ctx,
                          uint64_t generation,
                          bool allowWithSehradiomanager = true,
                          smd_raw_ind_cb indCb = nullptr) {
        if (backend_ != HalBackend::HIDL_SEH_RADIO_2X &&
            backend_ != HalBackend::AIDL_SEH_RADIO_BRIDGE) {
            lastError_ = "no_bridge_shim_for_backend";
            return false;
        }
        if (isShimLoaded() && activeBackend_ == backend_) return true;
        if (isShimLoaded() && activeBackend_ != backend_) {
            unloadShim();
        }
        if (!allowWithSehradiomanager) {
            OwnerCheckResult owner = checkRadioOwnerConflict();
            if (owner.conflict) {
                lastError_ = "owner_conflict:sehradiomanager_pid=" + owner.ownerPid;
                return false;
            }
        }
        const bool isAidl = (backend_ == HalBackend::AIDL_SEH_RADIO_BRIDGE);
        const char* tag = isAidl ? "aidl" : "hidl";
        const std::string& path = isAidl ? aidlShimPath_ : hidlShimPath_;
        ShimOps& ops = isAidl ? aidlOps_ : hidlOps_;
        if (ops.handle == nullptr) {
            if (!fileExists(path.c_str())) {
                lastError_ = std::string(tag) + "_shim_missing:" + path;
                return false;
            }
            ops.handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (!ops.handle) {
                const char* err = dlerror();
                lastError_ = std::string(tag) + "_shim_dlopen_failed:" + (err ? err : "unknown");
                return false;
            }
            const char* pfx = isAidl ? "smd_aidl_" : "smd_hidl_";
            ops.initFn = reinterpret_cast<smd_hidl_init_fn>(
                    dlsym(ops.handle, (std::string(pfx) + "init").c_str()));
            ops.setIndCbFn = reinterpret_cast<smd_hidl_set_ind_cb_fn>(
                    dlsym(ops.handle, (std::string(pfx) + "set_ind_cb").c_str()));
            ops.attachFn = reinterpret_cast<smd_hidl_attach_responses_fn>(
                    dlsym(ops.handle, (std::string(pfx) + "attach_responses").c_str()));
            ops.submitFn = reinterpret_cast<smd_hidl_submit_raw_fn>(
                    dlsym(ops.handle, (std::string(pfx) + "submit_raw").c_str()));
            ops.shutdownFn = reinterpret_cast<smd_hidl_shutdown_fn>(
                    dlsym(ops.handle, (std::string(pfx) + "shutdown").c_str()));
        }
        if (!ops.initFn || !ops.attachFn || !ops.submitFn || !ops.shutdownFn) {
            lastError_ = std::string(tag) + "_shim_missing_symbols";
            return false;
        }
        if (ops.initFn(rspCb, diedCb, ctx, generation) != 0) {
            lastError_ = std::string(tag) + "_shim_init_failed";
            return false;
        }
        if (ops.setIndCbFn != nullptr) {
            ops.setIndCbFn(indCb);
        }
        ops.initialized = true;
        activeOps_ = ops;
        activeBackend_ = backend_;
        lastError_.clear();
        return true;
    }

    bool attachResponses(int32_t slotIndex, bool allowWithSehradiomanager = true) {
        if (!allowWithSehradiomanager) {
            OwnerCheckResult owner = checkRadioOwnerConflict();
            if (owner.conflict) {
                lastError_ = "owner_conflict:sehradiomanager_pid=" + owner.ownerPid;
                return false;
            }
        }
        const char* tag = (activeBackend_ == HalBackend::AIDL_SEH_RADIO_BRIDGE) ? "aidl" : "hidl";
        if (activeOps_.attachFn == nullptr) {
            lastError_ = std::string(tag) + "_shim_not_loaded";
            return false;
        }
        if (activeOps_.attachFn(slotIndex) != 0) {
            lastError_ = std::string(tag) + "_attach_responses_failed";
            return false;
        }
        lastError_.clear();
        return true;
    }

    void unloadShim() {
        if (activeOps_.shutdownFn != nullptr) {
            activeOps_.shutdownFn();
        }
        // Do NOT call dlclose(): libhidlbase/libbinder_ndk register global atexit
        // destructors whose code pages must stay mapped until process exit.
        hidlOps_.initialized = false;
        aidlOps_.initialized = false;
        activeOps_.initialized = false;
        activeOps_.attachFn = nullptr;
        activeOps_.submitFn = nullptr;
        activeOps_.shutdownFn = nullptr;
        activeBackend_ = HalBackend::NONE;
    }

    RawSubmitStatus submitRaw(int32_t slotIndex,
                              int32_t serial,
                              const std::vector<uint8_t>& frame) override {
        if (slotIndex < 0 || slotIndex > 1 || serial <= 0 || frame.empty() ||
            frame.size() > kMaxRawResponsePayload) {
            lastError_ = "invalid_raw_submit_args";
            return RawSubmitStatus::LOCAL_REJECTED;
        }
        if (backend_ == HalBackend::AIDL_SEH_RADIO_NETWORK) {
            lastError_ = "aidl_binder_adapter_not_attached";
            return RawSubmitStatus::LOCAL_REJECTED;
        }
        if (backend_ == HalBackend::HIDL_SEH_RADIO_2X ||
            backend_ == HalBackend::AIDL_SEH_RADIO_BRIDGE) {
            const char* tag = (backend_ == HalBackend::AIDL_SEH_RADIO_BRIDGE) ? "aidl" : "hidl";
            if (activeOps_.submitFn == nullptr) {
                lastError_ = std::string(tag) + "_shim_not_loaded";
                return RawSubmitStatus::LOCAL_REJECTED;
            }
            int rc = activeOps_.submitFn(slotIndex, serial, frame.data(), frame.size());
            if (rc == 0) {
                lastError_.clear();
                return RawSubmitStatus::SUBMITTED;
            }
            if (rc == -1) {
                lastError_ = std::string(tag) + "_shim_local_rejected";
                return RawSubmitStatus::LOCAL_REJECTED;
            }
            lastError_ = std::string(tag) + "_shim_transport_error";
            return RawSubmitStatus::TRANSPORT_ERROR;
        }
        lastError_ = "no_supported_radio_hal_detected";
        return RawSubmitStatus::LOCAL_REJECTED;
    }

private:
    struct ShimOps {
        void* handle = nullptr;
        bool initialized = false;
        smd_hidl_init_fn initFn = nullptr;
        smd_hidl_set_ind_cb_fn setIndCbFn = nullptr;
        smd_hidl_attach_responses_fn attachFn = nullptr;
        smd_hidl_submit_raw_fn submitFn = nullptr;
        smd_hidl_shutdown_fn shutdownFn = nullptr;
    };

    HalBackend backend_ = HalBackend::NONE;
    HalBackend activeBackend_ = HalBackend::NONE;
    std::string hidlShimPath_;
    std::string aidlShimPath_;
    std::string lastError_;
    ShimOps hidlOps_;
    ShimOps aidlOps_;
    ShimOps activeOps_;
};

// Single-client fd-based death registry for EngineeringSessionCore.
class SocketClientDeathRegistry final : public IDeathRegistry {
public:
    bool linkToken(TokenId token) override {
        if (token == kInvalidToken) return false;
        linkedToken_.store(token, std::memory_order_release);
        return true;
    }

    void unlinkToken(TokenId token) override {
        TokenId expected = token;
        (void)linkedToken_.compare_exchange_strong(
                expected, kInvalidToken, std::memory_order_acq_rel);
    }

    TokenId linkedToken() const { return linkedToken_.load(std::memory_order_acquire); }

private:
    std::atomic<TokenId> linkedToken_{kInvalidToken};
};

}  // namespace smd
