#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
: "${LOS_ROOT:?Set LOS_ROOT=/path/to/lineage}"

if [ -z "${CLANG_DIR:-}" ]; then
  CLANG_DIR="$(find "$LOS_ROOT/prebuilts/clang/host/linux-x86" -maxdepth 1 -type d -name 'clang-r*' 2>/dev/null | sort -V | tail -n 1 || true)"
fi
if [ -z "$CLANG_DIR" ] || [ ! -x "$CLANG_DIR/bin/clang++" ]; then
  echo "ERROR: Could not locate clang prebuilt under $LOS_ROOT/prebuilts/clang/host/linux-x86 (set CLANG_DIR)" >&2
  exit 1
fi
CLANG="$CLANG_DIR/bin/clang++"
LLD="$CLANG_DIR/bin/ld.lld"
LLVM_STRIP="$CLANG_DIR/bin/llvm-strip"
LLVM_NM="$CLANG_DIR/bin/llvm-nm"
CLANG_RES_INC="$(find "$CLANG_DIR/lib/clang" -maxdepth 2 -type d -name 'include' 2>/dev/null | sort -V | tail -n 1 || true)"

if [ -z "${DEVICE:-}" ]; then
  for d in "$LOS_ROOT/out/target/product"/*; do
    if [ -e "$d/system/lib64/libhidlbase.so" ] || [ -e "$d/system/lib64/libbinder_ndk.so" ]; then
      DEVICE="$(basename "$d")"
      break
    fi
  done
fi
PRODUCT_OUT="${DEVICE:+$LOS_ROOT/out/target/product/$DEVICE}"

OUT_BIN="$REPO_ROOT/module/bin/servicemoded"
OUT_ZIP="$REPO_ROOT/build/servicemode-bridge.zip"
BUILD_TMP="$REPO_ROOT/build/daemon"

mkdir -p "$BUILD_TMP" "$REPO_ROOT/module/bin"

echo "=== Using LOS_ROOT=$LOS_ROOT DEVICE=${DEVICE:-none} CLANG=$(basename "$CLANG_DIR") ==="
echo "=== Building servicemoded (ARM64 Android API 29+ PIE) ==="
CRTBEGIN="$LOS_ROOT/out/soong/.intermediates/bionic/libc/crtbegin_dynamic/android_arm64_armv8-a/crtbegin_dynamic.o"
CRTEND="$LOS_ROOT/out/soong/.intermediates/bionic/libc/crtend_android/android_arm64_armv8-a/crtend_android.o"
LIBC_STUB="$LOS_ROOT/out/soong/.intermediates/bionic/libc/libc.ndk/android_arm64_armv8-a_sdk_shared_30/libc.so"
LIBM_STUB="$LOS_ROOT/out/soong/.intermediates/bionic/libm/libm.ndk/android_arm64_armv8-a_sdk_shared_30/libm.so"
LIBDL_STUB="$LOS_ROOT/out/soong/.intermediates/bionic/libdl/libdl.ndk/android_arm64_armv8-a_sdk_shared_30/libdl.so"
LIBCXX_STATIC="$CLANG_DIR/android_libc++/platform/aarch64/lib/libc++_static.a"
LIBCXXABI_STATIC="$CLANG_DIR/android_libc++/platform/aarch64/lib/libc++abi.a"
LIBUNWIND_STATIC="$CLANG_DIR/runtimes_ndk_cxx/aarch64/libunwind.a"

# Collect generated bionic / kernel headers from the LineageOS tree
INC_ARGS=(
  -I"$REPO_ROOT/daemon/src"
  -isystem "$LOS_ROOT/external/libcxx/include"
  -isystem "$LOS_ROOT/external/libcxxabi/include"
  -isystem "$CLANG_RES_INC"
  -isystem "$LOS_ROOT/bionic/libc/include"
  -isystem "$LOS_ROOT/bionic/libc/kernel/uapi"
  -isystem "$LOS_ROOT/bionic/libc/kernel/uapi/asm-arm64"
  -isystem "$LOS_ROOT/bionic/libc/kernel/android/scsi"
  -isystem "$LOS_ROOT/bionic/libc/kernel/android/uapi"
)

"$CLANG" \
  --target=aarch64-linux-android29 \
  -std=gnu++20 -O2 -Wall -Wextra -Werror \
  -fno-exceptions -fno-rtti \
  -ffunction-sections -fdata-sections -fvisibility=hidden \
  -nostdinc -nostdinc++ \
  "${INC_ARGS[@]}" \
  -fPIE -c "$REPO_ROOT/daemon/src/servicemoded.cpp" \
  -o "$BUILD_TMP/servicemoded.o"

# Link static libc++ (no dependency on ROM's /system/lib64/libc++.so)
LD_LIBS=()
if [ -f "$LIBCXX_STATIC" ]; then LD_LIBS+=("$LIBCXX_STATIC"); fi
if [ -f "$LIBCXXABI_STATIC" ]; then LD_LIBS+=("$LIBCXXABI_STATIC"); fi
# Statically resolve _Unwind_* references before libc stub so Android 9/10 (pre-LIBC_R) can run.
if [ -f "$LIBUNWIND_STATIC" ]; then LD_LIBS+=("$LIBUNWIND_STATIC"); fi
LIBCXX_SHARED="${PRODUCT_OUT:+$PRODUCT_OUT/system/lib64/libc++.so}"
if [ ! -f "$LIBCXX_STATIC" ] && [ -n "$LIBCXX_SHARED" ] && [ -f "$LIBCXX_SHARED" ]; then
  LD_LIBS+=("$LIBCXX_SHARED")
fi
LIBC_SHARED="${PRODUCT_OUT:+$PRODUCT_OUT/system/lib64/libc.so}"
if [ -f "$LIBC_STUB" ]; then LD_LIBS+=("$LIBC_STUB"); elif [ -n "$LIBC_SHARED" ] && [ -f "$LIBC_SHARED" ]; then LD_LIBS+=("$LIBC_SHARED"); fi
if [ -f "$LIBM_STUB" ]; then LD_LIBS+=("$LIBM_STUB"); fi
if [ -f "$LIBDL_STUB" ]; then LD_LIBS+=("$LIBDL_STUB"); fi

# Also pass clang builtins if present
BUILTINS="$(find "$CLANG_DIR/lib/clang" -name 'libclang_rt.builtins-aarch64-android.a' 2>/dev/null | head -n 1 || true)"
if [ -n "$BUILTINS" ]; then LD_LIBS+=("$BUILTINS"); fi

"$LLD" \
  -pie --dynamic-linker /system/bin/linker64 \
  --gc-sections \
  -z max-page-size=16384 \
  -z relro -z now \
  "$CRTBEGIN" \
  "$BUILD_TMP/servicemoded.o" \
  "${LD_LIBS[@]}" \
  "$CRTEND" \
  -o "$BUILD_TMP/servicemoded.unstripped"

cp "$BUILD_TMP/servicemoded.unstripped" "$OUT_BIN"
"$LLVM_STRIP" --strip-all "$OUT_BIN"

# Fail the build if any _Unwind_* or post-Android-10 LIBC symbol leaks into dynamic undefined symbols.
if "$LLVM_NM" -Du "$OUT_BIN" | grep -qE '_Unwind_|@LIBC_[RSTU]'; then
  echo "ERROR: Forbidden undefined symbols found in $OUT_BIN:" >&2
  "$LLVM_NM" -Du "$OUT_BIN" | grep -E '_Unwind_|@LIBC_[RSTU]' >&2
  exit 1
fi

echo "=== Linked & stripped servicemoded (unstripped saved in build/daemon/) ==="
ls -lh "$BUILD_TMP/servicemoded.unstripped" "$OUT_BIN"
file "$OUT_BIN" || true
sha256sum "$OUT_BIN"

# Optional ROM-ABI-matched HIDL ISehBridge@2.0 shim (no hardware/samsung intermediates required)
SHIM_OUT="$REPO_ROOT/module/lib64/libservicemode_hidl_shim.so"
SHIM_MANAGER10_GEN="$LOS_ROOT/out/soong/.intermediates/system/libhidl/transport/manager/1.0/android.hidl.manager@1.0_genc++_headers/gen"
SHIM_BASE_GEN="$LOS_ROOT/out/soong/.intermediates/system/libhidl/transport/base/1.0/android.hidl.base@1.0_genc++_headers/gen"

ZIP_ITEMS=(META-INF module.prop customize.sh sepolicy.rule service.sh action.sh uninstall.sh allowed_certs.txt bin/servicemoded)
if [ -n "$PRODUCT_OUT" ] && [ -d "$SHIM_MANAGER10_GEN" ] && [ -d "$SHIM_BASE_GEN" ]; then
  echo "=== Building HIDL ISehBridge@2.0 shim (libservicemode_hidl_shim.so) ==="
  mkdir -p "$REPO_ROOT/module/lib64"
  "$CLANG" \
    --target=aarch64-linux-android29 \
    -std=gnu++20 -O2 -Wall -Wextra -Werror \
    -fno-exceptions -fno-rtti \
    -ffunction-sections -fdata-sections -fvisibility=hidden \
    -nostdinc -nostdinc++ \
    -fPIC \
    "${INC_ARGS[@]}" \
    -isystem "$LOS_ROOT/system/libhidl/base/include" \
    -isystem "$LOS_ROOT/system/libhidl/transport/include" \
    -isystem "$LOS_ROOT/system/libhwbinder/include" \
    -isystem "$LOS_ROOT/system/libfmq/base" \
    -isystem "$LOS_ROOT/system/core/libutils/include" \
    -isystem "$LOS_ROOT/system/core/libsystem/include" \
    -isystem "$LOS_ROOT/system/core/libcutils/include" \
    -isystem "$LOS_ROOT/system/logging/liblog/include" \
    -isystem "$LOS_ROOT/system/libbase/include" \
    -isystem "$SHIM_MANAGER10_GEN" \
    -isystem "$SHIM_BASE_GEN" \
    -c "$REPO_ROOT/daemon/src/SehBridgeShim.cpp" \
    -o "$BUILD_TMP/SehBridgeShim.o"

  "$LLD" \
    -shared --gc-sections -z max-page-size=16384 -z relro -z now \
    -rpath /system/lib64:/vendor/lib64 \
    -soname libservicemode_hidl_shim.so \
    "$BUILD_TMP/SehBridgeShim.o" \
    "$PRODUCT_OUT/system/lib64/libhidlbase.so" \
    "$PRODUCT_OUT/system/lib64/libutils.so" \
    "$PRODUCT_OUT/system/lib64/libcutils.so" \
    "$LIBCXX_SHARED" \
    "$LIBC_STUB" \
    "$LIBM_STUB" \
    "$LIBDL_STUB" \
    -o "$BUILD_TMP/libservicemode_hidl_shim.so.unstripped"

  cp "$BUILD_TMP/libservicemode_hidl_shim.so.unstripped" "$SHIM_OUT"
  "$LLVM_STRIP" --strip-all "$SHIM_OUT"
  if "$LLVM_NM" -Du "$SHIM_OUT" | grep -qE '_Unwind_|@LIBC_[RSTU]'; then
    echo "ERROR: Forbidden undefined symbols found in $SHIM_OUT:" >&2
    "$LLVM_NM" -Du "$SHIM_OUT" | grep -E '_Unwind_|@LIBC_[RSTU]' >&2
    exit 1
  fi
  ls -lh "$SHIM_OUT"
  sha256sum "$SHIM_OUT"
  ZIP_ITEMS+=(lib64/libservicemode_hidl_shim.so)
else
  echo "=== Skipping HIDL ISehBridge@2.0 shim (PRODUCT_OUT or libhidl base/manager headers not found) ==="
fi

# Pure libbinder_ndk AIDL ISehRadioBridge V1 shim (zero libc++.so / libhidlbase.so dependency)
AIDL_SHIM_OUT="$REPO_ROOT/module/lib64/libservicemode_aidl_shim.so"
LIBBINDER_NDK_SO="${PRODUCT_OUT:+$PRODUCT_OUT/system/lib64/libbinder_ndk.so}"
BINDER_NDK_INC="$LOS_ROOT/frameworks/native/libs/binder/ndk/include_ndk"
BINDER_PLATFORM_INC="$LOS_ROOT/frameworks/native/libs/binder/ndk/include_platform"
if [ -n "$LIBBINDER_NDK_SO" ] && [ -f "$LIBBINDER_NDK_SO" ] && [ -d "$BINDER_NDK_INC" ] && [ -d "$BINDER_PLATFORM_INC" ]; then
  echo "=== Building AIDL ISehRadioBridge V1 shim (libservicemode_aidl_shim.so) ==="
  mkdir -p "$REPO_ROOT/module/lib64"
  "$CLANG" \
    --target=aarch64-linux-android31 \
    -std=gnu++20 -O2 -Wall -Wextra -Werror \
    -fno-exceptions -fno-rtti \
    -ffunction-sections -fdata-sections -fvisibility=hidden \
    -nostdinc -nostdinc++ \
    -fPIC \
    "${INC_ARGS[@]}" \
    -isystem "$BINDER_NDK_INC" \
    -isystem "$BINDER_PLATFORM_INC" \
    -c "$REPO_ROOT/daemon/src/SehAidlBridgeShim.cpp" \
    -o "$BUILD_TMP/SehAidlBridgeShim.o"

  "$LLD" \
    -shared --gc-sections -z max-page-size=16384 -z relro -z now \
    -soname libservicemode_aidl_shim.so \
    "$BUILD_TMP/SehAidlBridgeShim.o" \
    "$LIBBINDER_NDK_SO" \
    "$LIBC_STUB" \
    "$LIBM_STUB" \
    "$LIBDL_STUB" \
    -o "$BUILD_TMP/libservicemode_aidl_shim.so.unstripped"

  cp "$BUILD_TMP/libservicemode_aidl_shim.so.unstripped" "$AIDL_SHIM_OUT"
  "$LLVM_STRIP" --strip-all "$AIDL_SHIM_OUT"

  # Verify zero libc++ / _Unwind_ / post-Android-10 LIBC / Android 12+ LIBBINDER_NDK leaks
  if "$LLVM_NM" -Du "$AIDL_SHIM_OUT" | grep -qE 'libc\+\+|_Z|_Unwind_|@LIBC_[RSTU]|@LIBBINDER_NDK3[1-9]'; then
    echo "ERROR: Forbidden undefined symbols found in $AIDL_SHIM_OUT:" >&2
    "$LLVM_NM" -Du "$AIDL_SHIM_OUT" | grep -E 'libc\+\+|_Z|_Unwind_|@LIBC_[RSTU]|@LIBBINDER_NDK3[1-9]' >&2
    exit 1
  fi
  ls -lh "$AIDL_SHIM_OUT"
  sha256sum "$AIDL_SHIM_OUT"
  ZIP_ITEMS+=(lib64/libservicemode_aidl_shim.so)
else
  echo "=== Skipping AIDL ISehRadioBridge V1 shim (libbinder_ndk.so / headers not found) ==="
fi

# Ensure allowed_certs.txt placeholder exists (user pins release/debug APK cert SHA-256)
if [ ! -f "$REPO_ROOT/module/allowed_certs.txt" ]; then
  cat > "$REPO_ROOT/module/allowed_certs.txt" <<'EOF'
# Add one 64-hex-character APK signing certificate SHA-256 per line.
# Root (uid 0) CLI checks are always allowed.
EOF
fi

echo "=== Packing Magisk/KernelSU/APatch module zip ==="
chmod 0755 "$REPO_ROOT/module/META-INF/com/google/android/update-binary" 2>/dev/null || true
rm -f "$OUT_ZIP"
(cd "$REPO_ROOT/module" && zip -r "$OUT_ZIP" "${ZIP_ITEMS[@]}")
ls -lh "$OUT_ZIP"
sha256sum "$OUT_ZIP"
