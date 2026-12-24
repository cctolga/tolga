#include "ReleaseCheck.h"

#include "Paths.h"  // utf8Path

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <vector>

extern "C" {
#include "monocypher-ed25519.h"
}

namespace releasecheck {
namespace {

bool base64Decode(const std::string& text, std::string& out) {
    static const std::string chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    out.clear();
    uint32_t bits = 0;
    int have = 0;
    for (char ch : text) {
        if (ch == '=' || ch == '\n' || ch == '\r' || ch == ' ' || ch == '\t') continue;
        const size_t v = chars.find(ch == '-' ? '+' : ch == '_' ? '/' : ch);
        if (v == std::string::npos) return false;
        bits = (bits << 6) | uint32_t(v);
        have += 6;
        if (have >= 8) {
            have -= 8;
            out.push_back(char((bits >> have) & 0xff));
        }
    }
    return true;
}

std::string hex(const uint8_t* bytes, size_t n) {
    static const char* digits = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        s += digits[bytes[i] >> 4];
        s += digits[bytes[i] & 15];
    }
    return s;
}

}  // namespace

bool verifySums(const std::string& sums, const std::string& sig, const std::string& publicKeyB64,
                std::string& error) {
    std::string pub;
    if (!base64Decode(publicKeyB64, pub) || pub.size() != 32) {
        error = "no release signing key in this build";
        return false;
    }
    if (sig.size() != 64) {
        error = "the signature isn't 64 bytes (" + std::to_string(sig.size()) + ")";
        return false;
    }
    if (crypto_ed25519_check(reinterpret_cast<const uint8_t*>(sig.data()), reinterpret_cast<const uint8_t*>(pub.data()),
                             reinterpret_cast<const uint8_t*>(sums.data()), sums.size()) != 0) {
        error = "the list of sums isn't signed with the release key";
        return false;
    }
    return true;
}

std::string sumFor(const std::string& sums, const std::string& name) {
    std::istringstream in(sums);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        // "<hex>  <name>" (sha512sum's own form; "<hex> *<name>" in binary mode)
        const size_t sp = line.find(' ');
        if (sp != 128) continue;
        size_t at = sp;
        while (at < line.size() && (line[at] == ' ' || line[at] == '*')) ++at;
        if (line.substr(at) != name) continue;
        std::string h = line.substr(0, 128);
        for (char& c : h)
            if (c >= 'A' && c <= 'F') c = char(c - 'A' + 'a');
        return h;
    }
    return {};
}

std::string sha512File(const std::string& path) {
    std::ifstream f(utf8Path(path), std::ios::binary);
    if (!f) return {};
    crypto_sha512_ctx ctx;
    crypto_sha512_init(&ctx);
    std::vector<char> buf(1 << 16);
    while (f) {
        f.read(buf.data(), std::streamsize(buf.size()));
        const std::streamsize n = f.gcount();
        if (n > 0) crypto_sha512_update(&ctx, reinterpret_cast<const uint8_t*>(buf.data()), size_t(n));
    }
    if (f.bad()) return {};
    uint8_t hash[64];
    crypto_sha512_final(&ctx, hash);
    return hex(hash, sizeof hash);
}

bool checkFile(const std::string& path, const std::string& name, const std::string& sums,
               const std::string& sig, const std::string& publicKeyB64, std::string& error) {
    if (!verifySums(sums, sig, publicKeyB64, error)) return false;
    const std::string want = sumFor(sums, name);
    if (want.empty()) {
        error = "the signed list has no " + name;
        return false;
    }
    const std::string got = sha512File(path);
    if (got.empty()) {
        error = "the download can't be read";
        return false;
    }
    if (got != want) {
        error = "the download isn't the file the release lists (" + got.substr(0, 12) + "... instead of " +
                want.substr(0, 12) + "...)";
        return false;
    }
    return true;
}

}  // namespace releasecheck
