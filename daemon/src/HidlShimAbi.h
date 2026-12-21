#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// C ABI boundary between statically-linked servicemoded and the
// vendor.samsung.hardware.radio.bridge@2.0::ISehBridge HIDL shim.
typedef void (*smd_raw_rsp_cb)(void* ctx,
                               uint64_t generation,
                               int32_t slotIndex,
                               int32_t responseType,
                               int32_t serial,
                               int32_t radioError,
                               const int8_t* data,
                               size_t length);

typedef void (*smd_raw_ind_cb)(void* ctx,
                               uint64_t generation,
                               int32_t slotIndex,
                               int32_t indicationType,
                               const int8_t* data,
                               size_t length);

typedef void (*smd_radio_died_cb)(void* ctx);

// Returns 0 on success, negative error code on failure.
// Acquires ISehBridge service proxies for slot1/slot2
// WITHOUT calling setResponseFunctions() until smd_hidl_attach_responses().
typedef int (*smd_hidl_init_fn)(smd_raw_rsp_cb rspCb,
                                smd_radio_died_cb diedCb,
                                void* ctx,
                                uint64_t generation);

// Optional unsolicited indication callback (strictly separate from rspCb).
typedef void (*smd_hidl_set_ind_cb_fn)(smd_raw_ind_cb indCb);

// Attaches ISehBridgeResponse/ISehBridgeIndication for the given slot.
typedef int (*smd_hidl_attach_responses_fn)(int32_t slotIndex);

// Returns 0 on submitted, -1 on local rejection, -2 on transport error.
typedef int (*smd_hidl_submit_raw_fn)(int32_t slotIndex,
                                      int32_t serial,
                                      const uint8_t* frame,
                                      size_t len);

typedef void (*smd_hidl_shutdown_fn)(void);

#ifdef __cplusplus
}
#endif
