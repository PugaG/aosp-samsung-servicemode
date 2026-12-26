#pragma once

#include <dirent.h>
#include <fcntl.h>
#include <sys/system_properties.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

namespace smd {

inline std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"':  out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

inline std::string readProp(const char* key) {
    char val[PROP_VALUE_MAX] = {};
    int len = __system_property_get(key, val);
    return len > 0 ? std::string(val, static_cast<size_t>(len)) : std::string();
}

inline bool readSmallFile(const char* path, char* buf, size_t cap, size_t* outLen) {
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = ::read(fd, buf, cap - 1);
    ::close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    if (outLen) *outLen = static_cast<size_t>(n);
    return true;
}

inline const char* readSelinuxMode() {
    char buf[16] = {};
    size_t n = 0;
    if (!readSmallFile("/sys/fs/selinux/enforce", buf, sizeof(buf), &n)) return "unknown";
    if (buf[0] == '1') return "Enforcing";
    if (buf[0] == '0') return "Permissive";
    return "unknown";
}

inline std::string runCmdTrimmed(const std::string& cmd, size_t maxBytes = 65536) {
    std::string out;
    std::string cleanCmd = "unset LD_LIBRARY_PATH; " + cmd;
    FILE* fp = popen(cleanCmd.c_str(), "r");
    if (!fp) return out;
    char buf[512];
    while (std::fgets(buf, sizeof(buf), fp) != nullptr) {
        out += buf;
        if (out.size() >= maxBytes) break;
    }
    pclose(fp);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) {
        out.pop_back();
    }
    return out;
}

inline const char* detectChipset(const std::string& hw, const std::string& platform) {
    std::string combined = hw + " " + platform;
    auto hasSmDigit = [&]() {
        size_t pos = 0;
        while ((pos = combined.find("sm", pos)) != std::string::npos) {
            if (pos + 2 < combined.size() && combined[pos + 2] >= '0' && combined[pos + 2] <= '9') {
                return true;
            }
            pos += 2;
        }
        return false;
    };
    if (combined.find("qcom") != std::string::npos ||
        combined.find("msm") != std::string::npos ||
        combined.find("lahaina") != std::string::npos ||
        combined.find("yupik") != std::string::npos ||
        combined.find("kona") != std::string::npos ||
        combined.find("kalama") != std::string::npos ||
        combined.find("taro") != std::string::npos ||
        combined.find("pineapple") != std::string::npos ||
        combined.find("bengal") != std::string::npos ||
        combined.find("holi") != std::string::npos ||
        hasSmDigit()) {
        return "qcom";
    }
    if (combined.find("exynos") != std::string::npos ||
        combined.find("s5e") != std::string::npos ||
        combined.find("universal") != std::string::npos ||
        combined.find("erd") != std::string::npos) {
        return "exynos";
    }
    if (combined.find("mt67") != std::string::npos ||
        combined.find("mt68") != std::string::npos ||
        combined.find("mt69") != std::string::npos ||
        combined.find("mtk") != std::string::npos) {
        return "mtk";
    }
    return "unknown";
}

struct VintfFlags {
    bool scanned = false;
    bool hidlRadioManifest = false;
    bool hidlBridgeManifest = false;
    bool aidlRadioManifest = false;
    bool aidlBridgeManifest = false;
};

// Format-aware scanner: reads each VINTF XML file and inspects <hal ...>...</hal> blocks
// so AIDL manifests (e.g. <hal format="aidl"><name>vendor.samsung.hardware.radio.bridge</name>)
// are never misclassified as HIDL.
inline void scanFileForVintf(const char* path, VintfFlags* flags) {
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    std::string xml;
    xml.reserve(8192);
    char buf[4096];
    while (xml.size() < 256 * 1024) {
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        xml.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);

    size_t pos = 0;
    while ((pos = xml.find("<hal", pos)) != std::string::npos) {
        // Ensure we matched a <hal> or <hal ...> tag, not <half...>.
        char nextCh = (pos + 4 < xml.size()) ? xml[pos + 4] : '\0';
        if (nextCh != '>' && nextCh != ' ' && nextCh != '\t' && nextCh != '\r' && nextCh != '\n') {
            pos += 4;
            continue;
        }
        size_t tagEnd = xml.find('>', pos);
        if (tagEnd == std::string::npos) break;
        std::string openTag = xml.substr(pos, tagEnd - pos + 1);
        size_t blockEnd = xml.find("</hal>", tagEnd);
        if (blockEnd == std::string::npos) blockEnd = xml.size();
        std::string body = xml.substr(tagEnd + 1, blockEnd - (tagEnd + 1));

        bool isOverride = openTag.find("override=\"true\"") != std::string::npos
                || openTag.find("override='true'") != std::string::npos;
        bool hasEndpoint = body.find("<interface") != std::string::npos
                || body.find("<fqname") != std::string::npos;
        if (isOverride && !hasEndpoint) {
            pos = (blockEnd < xml.size()) ? (blockEnd + 6) : xml.size();
            continue;
        }

        bool isAidl = openTag.find("format=\"aidl\"") != std::string::npos
                || openTag.find("format='aidl'") != std::string::npos;
        bool isHidl = openTag.find("format=\"hidl\"") != std::string::npos
                || openTag.find("format='hidl'") != std::string::npos
                || openTag.find("format=") == std::string::npos;

        bool hasBridge = body.find("vendor.samsung.hardware.radio.bridge") != std::string::npos;
        bool hasRadio = body.find("vendor.samsung.hardware.radio") != std::string::npos;
        if (isAidl) {
            if (hasBridge) flags->aidlBridgeManifest = true;
            if (hasRadio) flags->aidlRadioManifest = true;
        } else if (isHidl) {
            if (hasBridge) flags->hidlBridgeManifest = true;
            if (hasRadio) flags->hidlRadioManifest = true;
        }
        pos = (blockEnd < xml.size()) ? (blockEnd + 6) : xml.size();
    }
}

inline void scanVintfDir(const char* dirPath, VintfFlags* flags) {
    DIR* dir = opendir(dirPath);
    if (!dir) return;
    while (struct dirent* ent = readdir(dir)) {
        const char* name = ent->d_name;
        size_t len = std::strlen(name);
        if (len > 4 && std::strcmp(name + len - 4, ".xml") == 0) {
            std::string path(dirPath);
            path += '/';
            path += name;
            scanFileForVintf(path.c_str(), flags);
        }
    }
    closedir(dir);
}

inline const VintfFlags& getVintfFlags() {
    static VintfFlags cached;
    if (cached.scanned) return cached;
    cached.scanned = true;
    scanFileForVintf("/vendor/etc/vintf/manifest.xml", &cached);
    scanVintfDir("/vendor/etc/vintf/manifest", &cached);
    scanFileForVintf("/odm/etc/vintf/manifest.xml", &cached);
    scanVintfDir("/odm/etc/vintf/manifest", &cached);
    return cached;
}

struct OwnerPids {
    std::string mgrPid;
    std::string rildPid;
};

// Single /proc pass finds owner PIDs in < 1 ms with zero forks.
inline OwnerPids scanOwnerPids() {
    OwnerPids pids;
    DIR* dir = opendir("/proc");
    if (!dir) return pids;
    while (struct dirent* ent = readdir(dir)) {
        const char* name = ent->d_name;
        if (name[0] < '0' || name[0] > '9') continue;
        char path[64];
        std::snprintf(path, sizeof(path), "/proc/%s/comm", name);
        char comm[64] = {};
        size_t n = 0;
        if (!readSmallFile(path, comm, sizeof(comm), &n)) continue;
        while (n > 0 && (comm[n - 1] == '\n' || comm[n - 1] == '\r')) comm[--n] = '\0';
        if (std::strcmp(comm, "sehradiomanager") == 0) {
            if (pids.mgrPid.empty()) pids.mgrPid = name;
        } else if (std::strcmp(comm, "rild") == 0 ||
                   std::strcmp(comm, "mtkrild") == 0 ||
                   std::strcmp(comm, "mtkfusionrild") == 0 ||
                   std::strcmp(comm, "qcrild") == 0 ||
                   std::strcmp(comm, "qcrilNrd") == 0 ||
                   std::strcmp(comm, "rild_exynos") == 0) {
            if (pids.rildPid.empty()) pids.rildPid = name;
        }
    }
    closedir(dir);
    return pids;
}

inline bool probeFileExists(const char* path) {
    return ::access(path, F_OK) == 0;
}

inline std::string readSelinuxContext(const char* path) {
    char buf[128] = {};
    size_t n = 0;
    if (!readSmallFile(path, buf, sizeof(buf), &n)) return "unknown";
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == '\0')) {
        buf[--n] = '\0';
    }
    return n > 0 ? std::string(buf, n) : std::string("unknown");
}

inline std::string buildProbeJson(bool certPinsConfigured,
                                  const std::string& sessionState = "COLD_START_REQUIRED",
                                  bool socketLabelOk = false,
                                  const std::string& lastShimError = "") {
    std::string model = readProp("ro.product.model");
    std::string device = readProp("ro.product.device");
    std::string hw = readProp("ro.hardware");
    std::string platform = readProp("ro.board.platform");
    const char* selinux = readSelinuxMode();
    const char* chipset = detectChipset(hw, platform);

    // Single time-bounded service list covers ISehRadioNetwork and ISehRadioBridge.
    std::string aidlList = runCmdTrimmed(
            "/system/bin/timeout 2 /system/bin/service list 2>/dev/null | grep -iE 'ISehRadioNetwork|ISehRadioBridge' || true", 4096);
    bool aidlSlot1 = aidlList.find("ISehRadioNetwork/slot1") != std::string::npos;
    bool aidlSlot2 = aidlList.find("ISehRadioNetwork/slot2") != std::string::npos;
    bool aidlBridgeSlot1 = aidlList.find("ISehRadioBridge/slot1") != std::string::npos;
    bool aidlBridgeSlot2 = aidlList.find("ISehRadioBridge/slot2") != std::string::npos;

    // Cached VINTF manifest scan + single time-bounded lshal call
    const VintfFlags& vintf = getVintfFlags();
    bool hidlRadioManifest = vintf.hidlRadioManifest;
    bool hidlBridgeManifest = vintf.hidlBridgeManifest;
    bool hasLshal = (::access("/system/bin/lshal", X_OK) == 0);
    std::string lshalOut = hasLshal
            ? runCmdTrimmed("/system/bin/timeout 2 /system/bin/lshal -i 2>/dev/null | grep -i 'vendor.samsung.hardware.radio' || true", 8192)
            : std::string();
    bool hidlRadioLive = lshalOut.find("ISehRadio") != std::string::npos;
    bool hidlBridge21Live = lshalOut.find("radio.bridge@2.1::ISehBridge") != std::string::npos;
    bool hidlBridgeLive = (lshalOut.find("radio.bridge@2.0::ISehBridge") != std::string::npos)
            || hidlBridge21Live;

    // Single /proc pass for owner / competing daemon PIDs + SELinux contexts
    OwnerPids owners = scanOwnerPids();
    std::string daemonContext = readSelinuxContext("/proc/self/attr/current");
    std::string rildContext = "unknown";
    if (!owners.rildPid.empty()) {
        std::string rildAttrPath("/proc/");
        rildAttrPath += owners.rildPid;
        rildAttrPath += "/attr/current";
        rildContext = readSelinuxContext(rildAttrPath.c_str());
    }

    // ISehBridge (HIDL or AIDL) does NOT conflict with vendor.sehradiomanager (ISehRadio).
    bool hasLiveHidlBridge = hidlBridgeLive;
    bool hasLiveAidlBridge = aidlBridgeSlot1 || aidlBridgeSlot2;
    bool ownerConflict = !hasLiveHidlBridge && !hidlBridgeManifest
            && !hasLiveAidlBridge && !vintf.aidlBridgeManifest
            && !owners.mgrPid.empty();
    // Match detectPreferredBackend() priority order so Diagnostics and runtime dispatch agree.
    const char* recommendedHal = "none";
    if (hasLiveHidlBridge) {
        recommendedHal = "hidl";
    } else if (hasLiveAidlBridge || vintf.aidlBridgeManifest) {
        recommendedHal = "aidl";
    } else if (hidlRadioLive || hidlBridgeManifest || hidlRadioManifest) {
        recommendedHal = "hidl";
    } else if (aidlSlot1 || aidlSlot2 || vintf.aidlRadioManifest) {
        recommendedHal = "aidl";
    }

    bool hidlShimPresent = probeFileExists(
            "/data/adb/modules/samsung_servicemode_bridge/lib64/libservicemode_hidl_shim.so");
    bool aidlShimPresent = probeFileExists(
            "/data/adb/modules/samsung_servicemode_bridge/lib64/libservicemode_aidl_shim.so");
    bool liveSupported = (hidlShimPresent && (hidlBridgeLive || hidlBridgeManifest))
            || (aidlShimPresent && (aidlBridgeSlot1 || aidlBridgeSlot2 || vintf.aidlBridgeManifest));

    auto tf = [](bool b) { return b ? "true" : "false"; };
    std::string js;
    js.reserve(704);
    js += "{\"protocolVersion\":1,\"milestone\":\"0.2.0\",\"daemonVersion\":\"0.2.0\",\"model\":\"";
    js += jsonEscape(model);
    js += "\",\"device\":\"";
    js += jsonEscape(device);
    js += "\",\"hardware\":\"";
    js += jsonEscape(hw);
    js += "\",\"platform\":\"";
    js += jsonEscape(platform);
    js += "\",\"chipset\":\"";
    js += chipset;
    js += "\",\"selinux\":\"";
    js += selinux;
    js += "\",\"daemonContext\":\"";
    js += jsonEscape(daemonContext);
    js += "\",\"rildContext\":\"";
    js += jsonEscape(rildContext);
    js += "\",\"socketLabelOk\":";
    js += tf(socketLabelOk);
    js += ",\"certPinsConfigured\":";
    js += tf(certPinsConfigured);
    js += ",\"sessionState\":\"";
    js += jsonEscape(sessionState);
    js += "\",\"hidlShimPresent\":";
    js += tf(hidlShimPresent);
    js += ",\"aidlShimPresent\":";
    js += tf(aidlShimPresent);
    js += ",\"aidlRadio\":{\"slot1\":";
    js += tf(aidlSlot1);
    js += ",\"slot2\":";
    js += tf(aidlSlot2);
    js += ",\"bridgeSlot1\":";
    js += tf(aidlBridgeSlot1);
    js += ",\"bridgeSlot2\":";
    js += tf(aidlBridgeSlot2);
    js += "},\"hidlRadio\":{\"manifest\":";
    js += tf(hidlRadioManifest);
    js += ",\"bridgeManifest\":";
    js += tf(hidlBridgeManifest);
    js += ",\"live\":";
    js += tf(hidlRadioLive);
    js += ",\"bridgeLive\":";
    js += tf(hidlBridgeLive);
    js += ",\"bridge21Live\":";
    js += tf(hidlBridge21Live);
    js += "},\"owners\":{\"sehradiomanagerPid\":\"";
    js += jsonEscape(owners.mgrPid);
    js += "\",\"rildPid\":\"";
    js += jsonEscape(owners.rildPid);
    js += "\"},\"ownerConflict\":";
    js += tf(ownerConflict);
    js += ",\"recommendedHal\":\"";
    js += recommendedHal;
    js += "\",\"rawTimeoutMs\":3500,\"liveSupported\":";
    js += tf(liveSupported);
    js += ",\"lastShimError\":\"";
    js += jsonEscape(lastShimError);
    js += "\"}";
    return js;
}

}  // namespace smd
