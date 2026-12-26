#pragma once

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace smd {

struct PeerInfo {
    uid_t uid = 0;
    pid_t pid = 0;
    std::string startTime;
    std::string packageName;
    bool authorized = false;
    std::string reason;
};

namespace crypto {

inline uint32_t rotr(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32 - n));
}

inline void sha256Block(uint32_t h[8], const uint8_t block[64]) {
    static constexpr uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
               (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
               static_cast<uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = hh + S1 + ch + k[i] + w[i];
        uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

// Zero-allocation streaming FIPS 180-4 SHA-256 (zero external dependencies).
inline std::string sha256Hex(const uint8_t* data, size_t len) {
    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };

    size_t off = 0;
    while (off + 64 <= len) {
        sha256Block(h, data + off);
        off += 64;
    }

    uint8_t tail[128] = {};
    size_t rem = len - off;
    if (rem > 0) std::memcpy(tail, data + off, rem);
    tail[rem++] = 0x80;
    size_t totalTail = (rem <= 56) ? 64 : 128;
    uint64_t bitLen = static_cast<uint64_t>(len) * 8ULL;
    for (int i = 0; i < 8; ++i) {
        tail[totalTail - 1 - static_cast<size_t>(i)] =
                static_cast<uint8_t>((bitLen >> (i * 8)) & 0xFFu);
    }
    sha256Block(h, tail);
    if (totalTail == 128) sha256Block(h, tail + 64);

    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(64, '0');
    for (int i = 0; i < 8; ++i) {
        for (int j = 0; j < 4; ++j) {
            uint8_t byte = static_cast<uint8_t>((h[i] >> ((3 - j) * 8)) & 0xFFu);
            out[static_cast<size_t>(i * 8 + j * 2)] = kHex[byte >> 4];
            out[static_cast<size_t>(i * 8 + j * 2 + 1)] = kHex[byte & 0x0Fu];
        }
    }
    return out;
}

}  // namespace crypto

namespace apk_sig {

inline uint32_t readU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t readU64(const uint8_t* p) {
    return static_cast<uint64_t>(readU32(p)) |
           (static_cast<uint64_t>(readU32(p + 4)) << 32);
}

inline bool readLenPrefixed(const uint8_t* buf, size_t bufLen, size_t* pos,
                            const uint8_t** outPtr, size_t* outLen) {
    if (*pos + 4 > bufLen) return false;
    uint32_t len = readU32(buf + *pos);
    *pos += 4;
    if (*pos + len > bufLen) return false;
    *outPtr = buf + *pos;
    *outLen = len;
    *pos += len;
    return true;
}

inline bool preadAll(int fd, uint8_t* buf, size_t len, uint64_t offset) {
    size_t got = 0;
    while (got < len) {
        ssize_t n = ::pread(fd, buf + got, len - got, static_cast<off_t>(offset + got));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

// Extracts X.509 certificate SHA-256 digests from APK Signature Scheme v2 (0x7109871a)
// and v3 (0xf05368c0) blocks inside `APK Sig Block 42`.
inline std::vector<std::string> extractCertSha256s(const std::string& apkPath) {
    std::vector<std::string> certs;
    int fd = ::open(apkPath.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return certs;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 22 ||
        (st.st_uid != 0 && st.st_uid != 1000)) {
        ::close(fd);
        return certs;
    }
    const uint64_t fileSize = static_cast<uint64_t>(st.st_size);

    // 1. Fast path: check last 22 bytes (standard no-comment ZIP EOCD) before reading 64 KB.
    uint32_t cdOffset = 0;
    uint8_t eocd22[22];
    bool foundEocd = false;
    if (preadAll(fd, eocd22, 22, fileSize - 22) &&
        eocd22[0] == 0x50 && eocd22[1] == 0x4b && eocd22[2] == 0x05 && eocd22[3] == 0x06 &&
        eocd22[20] == 0 && eocd22[21] == 0) {
        cdOffset = readU32(eocd22 + 16);
        foundEocd = true;
    } else {
        size_t searchLen = static_cast<size_t>(std::min<uint64_t>(fileSize, 65557));
        std::vector<uint8_t> tail(searchLen);
        if (preadAll(fd, tail.data(), searchLen, fileSize - searchLen)) {
            for (int64_t i = static_cast<int64_t>(searchLen) - 22; i >= 0; --i) {
                if (tail[static_cast<size_t>(i)] == 0x50 &&
                    tail[static_cast<size_t>(i + 1)] == 0x4b &&
                    tail[static_cast<size_t>(i + 2)] == 0x05 &&
                    tail[static_cast<size_t>(i + 3)] == 0x06) {
                    uint16_t commentLen = static_cast<uint16_t>(tail[static_cast<size_t>(i + 20)]) |
                            (static_cast<uint16_t>(tail[static_cast<size_t>(i + 21)]) << 8);
                    if (commentLen != static_cast<uint64_t>(searchLen) - static_cast<uint64_t>(i) - 22u) {
                        continue;
                    }
                    cdOffset = readU32(tail.data() + static_cast<size_t>(i) + 16);
                    foundEocd = true;
                    break;
                }
            }
        }
    }
    if (!foundEocd || cdOffset < 32 || cdOffset > fileSize) {
        ::close(fd);
        return certs;
    }

    // 2. Read APK Signing Block footer right before Central Directory
    uint8_t footer[24];
    if (!preadAll(fd, footer, 24, cdOffset - 24) ||
        std::memcmp(footer + 8, "APK Sig Block 42", 16) != 0) {
        ::close(fd);
        return certs;
    }
    uint64_t blockSizeFooter = readU64(footer);
    if (blockSizeFooter < 24 || blockSizeFooter + 8 > cdOffset || blockSizeFooter > 16 * 1024 * 1024) {
        ::close(fd);
        return certs;
    }

    uint64_t blockStart = cdOffset - blockSizeFooter - 8;
    std::vector<uint8_t> block(static_cast<size_t>(blockSizeFooter + 8));
    if (!preadAll(fd, block.data(), block.size(), blockStart) ||
        readU64(block.data()) != blockSizeFooter) {
        ::close(fd);
        return certs;
    }
    ::close(fd);

    // 3. Walk ID-value pairs
    size_t pos = 8;
    size_t pairsEnd = block.size() - 24;
    while (pos + 12 <= pairsEnd) {
        uint64_t pairLen = readU64(block.data() + pos);
        pos += 8;
        if (pairLen < 4 || pos + pairLen > pairsEnd) break;
        uint32_t id = readU32(block.data() + pos);
        const uint8_t* val = block.data() + pos + 4;
        size_t valLen = static_cast<size_t>(pairLen - 4);
        pos += static_cast<size_t>(pairLen);

        if (id != 0x7109871au && id != 0xf05368c0u && id != 0x1b93ad61u) continue;

        size_t sp = 0;
        const uint8_t* signers = nullptr;
        size_t signersLen = 0;
        if (!readLenPrefixed(val, valLen, &sp, &signers, &signersLen)) continue;

        size_t sIdx = 0;
        while (sIdx < signersLen) {
            const uint8_t* signer = nullptr;
            size_t signerLen = 0;
            if (!readLenPrefixed(signers, signersLen, &sIdx, &signer, &signerLen)) break;

            size_t dp = 0;
            const uint8_t* signedData = nullptr;
            size_t signedDataLen = 0;
            if (!readLenPrefixed(signer, signerLen, &dp, &signedData, &signedDataLen)) continue;

            size_t sdPos = 0;
            const uint8_t* digests = nullptr;
            size_t digestsLen = 0;
            if (!readLenPrefixed(signedData, signedDataLen, &sdPos, &digests, &digestsLen)) continue;

            const uint8_t* certSeq = nullptr;
            size_t certSeqLen = 0;
            if (!readLenPrefixed(signedData, signedDataLen, &sdPos, &certSeq, &certSeqLen)) continue;

            size_t cp = 0;
            while (cp < certSeqLen) {
                const uint8_t* certBytes = nullptr;
                size_t certLen = 0;
                if (!readLenPrefixed(certSeq, certSeqLen, &cp, &certBytes, &certLen)) break;
                if (certLen > 0) {
                    certs.push_back(crypto::sha256Hex(certBytes, certLen));
                }
            }
        }
    }
    return certs;
}

}  // namespace apk_sig

// Authenticates Unix socket callers via SO_PEERCRED + cached (uid, starttime)
// package lookup and direct APK Signature Scheme v2/v3 X.509 cert SHA-256 verification.
class PeerAuthenticator {
public:
    explicit PeerAuthenticator(std::string certFilePath,
                               std::string expectedPkg = "dev.servicemode.aosp")
        : certFilePath_(std::move(certFilePath)),
          expectedPkg_(std::move(expectedPkg)) {
        reloadAllowedCerts();
    }

    void reloadAllowedCerts() {
        std::lock_guard<std::mutex> lock(mu_);
        allowedCerts_.clear();
        cache_.clear();
        struct stat st {};
        if (stat(certFilePath_.c_str(), &st) == 0) {
            lastCertMtime_ = st.st_mtime;
            lastCertMtimeNsec_ = st.st_mtim.tv_nsec;
            lastCertSize_ = st.st_size;
        } else {
            lastCertMtime_ = 0;
            lastCertMtimeNsec_ = 0;
            lastCertSize_ = 0;
        }
        FILE* fp = std::fopen(certFilePath_.c_str(), "rb");
        if (!fp) return;
        char buf[512];
        while (std::fgets(buf, sizeof(buf), fp) != nullptr) {
            char* hash = std::strchr(buf, '#');
            if (hash) *hash = '\0';
            std::string hex = normalizeHex(buf);
            if (hex.size() == 64) {
                allowedCerts_.insert(hex);
            }
        }
        std::fclose(fp);
    }

    void maybeReloadAllowedCerts() {
        struct stat st {};
        if (stat(certFilePath_.c_str(), &st) != 0) {
            bool hadPins = false;
            {
                std::lock_guard<std::mutex> lock(mu_);
                hadPins = (lastCertMtime_ != 0) || !allowedCerts_.empty();
            }
            if (hadPins) {
                reloadAllowedCerts();  // Fail closed when allowlist file is deleted.
            }
            return;
        }
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            changed = (st.st_mtime != lastCertMtime_)
                    || (st.st_mtim.tv_nsec != lastCertMtimeNsec_)
                    || (st.st_size != lastCertSize_);
        }
        if (changed) {
            reloadAllowedCerts();
        }
    }

    bool hasPinnedCerts() const {
        std::lock_guard<std::mutex> lock(mu_);
        return !allowedCerts_.empty();
    }

    PeerInfo authenticate(int clientFd) {
        PeerInfo info;
        struct ucred cred {};
        socklen_t credLen = sizeof(cred);
        if (getsockopt(clientFd, SOL_SOCKET, SO_PEERCRED, &cred, &credLen) != 0) {
            info.reason = "getsockopt(SO_PEERCRED) failed";
            return info;
        }
        info.uid = cred.uid;
        info.pid = cred.pid;
        info.startTime = readProcStartTime(cred.pid);

        if (cred.uid == 0) {
            info.packageName = "root";
            info.authorized = true;
            info.reason = "uid=0";
            return info;
        }

        maybeReloadAllowedCerts();

        bool canCache = !info.startTime.empty() && info.startTime != "0";
        std::string cacheKey = std::to_string(cred.uid) + ":" + info.startTime;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (allowedCerts_.empty()) {
                info.reason = "no_pinned_certs_configured";
                return info;
            }
            if (canCache) {
                auto it = cache_.find(cacheKey);
                if (it != cache_.end()) {
                    return it->second;
                }
            }
        }

        std::string pkg = resolvePackageForUid(cred.uid, expectedPkg_);
        info.packageName = pkg;
        if (pkg.empty()) {
            info.reason = "package_lookup_failed";
            return info;
        }
        if (pkg != expectedPkg_) {
            info.reason = "unexpected_package:" + pkg;
            return info;
        }

        std::string apkPath = resolveApkPath(cred.uid, pkg);
        if (apkPath.empty()) {
            info.reason = "apk_path_lookup_failed";
            return info;
        }
        if (!isTrustedApkLocationAndOwner(apkPath)) {
            info.reason = "untrusted_apk_path_or_owner";
            return info;
        }

        auto certDigests = apk_sig::extractCertSha256s(apkPath);
        if (certDigests.empty()) {
            info.reason = "no_v2_v3_cert_found";
            return info;
        }

        bool matched = false;
        {
            std::lock_guard<std::mutex> lock(mu_);
            for (const auto& d : certDigests) {
                if (allowedCerts_.count(d) > 0) {
                    matched = true;
                    break;
                }
            }
            info.authorized = matched;
            info.reason = matched ? "cert_pinned_ok" : ("cert_mismatch:" + certDigests[0].substr(0, 12));
            if (matched && canCache) {
                if (cache_.size() > 64) cache_.clear();
                cache_[cacheKey] = info;
            }
        }
        return info;
    }

private:
    static std::string normalizeHex(const char* raw) {
        std::string out;
        out.reserve(64);
        for (const char* p = raw; *p != '\0'; ++p) {
            unsigned char c = static_cast<unsigned char>(*p);
            if (std::isxdigit(c)) {
                out.push_back(static_cast<char>(std::tolower(c)));
            }
        }
        return out;
    }

    static std::string readProcStartTime(pid_t pid) {
        char path[64];
        std::snprintf(path, sizeof(path), "/proc/%d/stat", static_cast<int>(pid));
        int fd = ::open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return "0";
        char buf[1024];
        ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
        ::close(fd);
        if (n <= 0) return "0";
        buf[n] = '\0';
        char* rparen = std::strrchr(buf, ')');
        if (!rparen || rparen[1] == '\0' || rparen[2] == '\0') return "0";
        char* p = rparen + 2;
        char* tokStart = nullptr;
        char* tokEnd = nullptr;
        for (int i = 0; i < 20; ++i) {
            while (*p == ' ' || *p == '\t') ++p;
            if (*p == '\0') return "0";
            tokStart = p;
            while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n') ++p;
            tokEnd = p;
        }
        return (tokEnd > tokStart) ? std::string(tokStart, static_cast<size_t>(tokEnd - tokStart)) : "0";
    }

    static std::string resolvePackageForUid(uid_t uid, const std::string& expectedPkg) {
        uint32_t userId = static_cast<uint32_t>(uid) / 100000u;
        char cmd[160];
        std::snprintf(cmd, sizeof(cmd),
                      "/system/bin/timeout 3 /system/bin/cmd package list packages --user %u --uid %u 2>/dev/null",
                      userId, static_cast<uint32_t>(uid));
        std::string out = runCommand(cmd);
        std::string firstPkg;
        size_t pos = 0;
        while (pos < out.size()) {
            size_t nl = out.find('\n', pos);
            size_t end = (nl == std::string::npos) ? out.size() : nl;
            if (end - pos > 8 && out.compare(pos, 8, "package:") == 0) {
                size_t pStart = pos + 8;
                size_t pEnd = pStart;
                while (pEnd < end && out[pEnd] != ' ' && out[pEnd] != '\r') ++pEnd;
                std::string pkg = out.substr(pStart, pEnd - pStart);
                if (pkg == expectedPkg) return pkg;
                if (firstPkg.empty()) firstPkg = std::move(pkg);
            }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        if (!firstPkg.empty()) return firstPkg;
        // Fallback for Android 9/10 where `cmd package list packages --uid` may not be supported.
        uint32_t appId = static_cast<uint32_t>(uid) % 100000u;
        FILE* fp = std::fopen("/data/system/packages.list", "r");
        if (fp) {
            char line[512];
            while (std::fgets(line, sizeof(line), fp) != nullptr) {
                char pkgBuf[256] = {};
                unsigned long lineUid = 0;
                if (std::sscanf(line, "%255s %lu", pkgBuf, &lineUid) == 2) {
                    if (static_cast<uint32_t>(lineUid) == appId && expectedPkg == pkgBuf) {
                        std::fclose(fp);
                        return expectedPkg;
                    }
                }
            }
            std::fclose(fp);
        }
        return "";
    }

    static std::string resolveApkPath(uid_t uid, const std::string& pkg) {
        auto parsePath = [](const std::string& out) -> std::string {
            std::string fallbackPath;
            size_t pos = 0;
            while (pos < out.size()) {
                size_t nl = out.find('\n', pos);
                size_t end = (nl == std::string::npos) ? out.size() : nl;
                if (end - pos > 8 && out.compare(pos, 8, "package:") == 0) {
                    size_t pStart = pos + 8;
                    size_t pEnd = end;
                    while (pEnd > pStart && (out[pEnd - 1] == '\r' || out[pEnd - 1] == '\n')) --pEnd;
                    std::string path = out.substr(pStart, pEnd - pStart);
                    if (path.find("base.apk") != std::string::npos) return path;
                    if (fallbackPath.empty() && !path.empty()) fallbackPath = std::move(path);
                }
                if (nl == std::string::npos) break;
                pos = nl + 1;
            }
            return fallbackPath;
        };

        uint32_t userId = static_cast<uint32_t>(uid) / 100000u;
        std::string out = runCommand(
                "/system/bin/timeout 3 /system/bin/cmd package path --user "
                + std::to_string(userId) + " " + pkg + " 2>/dev/null");
        std::string path = parsePath(out);
        if (!path.empty()) return path;

        // Fallback for Android 9/10 where `cmd package path` does not support `--user`.
        out = runCommand("/system/bin/timeout 3 /system/bin/cmd package path " + pkg + " 2>/dev/null");
        return parsePath(out);
    }

    static bool isTrustedApkLocationAndOwner(const std::string& path) {
        bool validPrefix = path.rfind("/data/app/", 0) == 0
                || path.rfind("/system/", 0) == 0
                || path.rfind("/product/", 0) == 0
                || path.rfind("/system_ext/", 0) == 0;
        if (!validPrefix || path.find("..") != std::string::npos) return false;
        struct stat st {};
        if (::lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
        return st.st_uid == 0 || st.st_uid == 1000;
    }

    static std::string runCommand(const std::string& cmd) {
        std::string out;
        std::string cleanCmd = "unset LD_LIBRARY_PATH; " + cmd;
        FILE* fp = popen(cleanCmd.c_str(), "r");
        if (!fp) return out;
        char buf[512];
        while (std::fgets(buf, sizeof(buf), fp) != nullptr) {
            out += buf;
            if (out.size() > 65536) break;
        }
        pclose(fp);
        return out;
    }

    std::string certFilePath_;
    std::string expectedPkg_;
    mutable std::mutex mu_;
    std::set<std::string> allowedCerts_;
    std::unordered_map<std::string, PeerInfo> cache_;
    time_t lastCertMtime_ = 0;
    long lastCertMtimeNsec_ = 0;
    off_t lastCertSize_ = 0;
};

}  // namespace smd
