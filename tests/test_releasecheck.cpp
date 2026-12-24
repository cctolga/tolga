// The updater's check of a download against the release's signed sums (src/ReleaseCheck.cpp).
#include "Check.h"
#include "ReleaseCheck.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

extern "C" {
#include "monocypher-ed25519.h"
}

namespace {
std::string b64(const uint8_t* p, size_t n) {
    static const char* c = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string s;
    for (size_t i = 0; i < n; i += 3) {
        const uint32_t v = uint32_t(p[i]) << 16 | (i + 1 < n ? uint32_t(p[i + 1]) << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        s += c[v >> 18 & 63];
        s += c[v >> 12 & 63];
        s += i + 1 < n ? c[v >> 6 & 63] : '=';
        s += i + 2 < n ? c[v & 63] : '=';
    }
    return s;
}
std::string sign(const uint8_t sk[64], const std::string& msg) {
    uint8_t sig[64];
    crypto_ed25519_sign(sig, sk, reinterpret_cast<const uint8_t*>(msg.data()), msg.size());
    return std::string(reinterpret_cast<char*>(sig), 64);
}
}  // namespace

int main() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "tolga-test-release";
    fs::create_directories(dir);
    const std::string file = (dir / "Tolga-Player-Win.exe").string();
    {
        std::ofstream f(file, std::ios::binary);
        for (int i = 0; i < 200000; ++i) f.put(char(i * 7));
    }

    // a key from a fixed seed (the release key is made with OpenSSL; the same Ed25519)
    uint8_t seed[32], sk[64], pk[32];
    for (int i = 0; i < 32; ++i) seed[i] = uint8_t(i + 1);
    crypto_ed25519_key_pair(sk, pk, seed);
    const std::string pub = b64(pk, 32);

    std::printf("SHA-512\n");
    {
        const std::string abc = (dir / "abc").string();
        std::ofstream(abc, std::ios::binary) << "abc";
        CHECK_EQ(releasecheck::sha512File(abc),
                 std::string("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                             "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"));
        CHECK(releasecheck::sha512File((dir / "none").string()).empty());
    }

    const std::string sum = releasecheck::sha512File(file);
    const std::string sums = std::string(128, '0') + "  Tolga-Player-Mac.dmg\n" + sum + "  Tolga-Player-Win.exe\n";
    const std::string sig = sign(sk, sums);
    std::string e;

    std::printf("the list's lines\n");
    CHECK_EQ(releasecheck::sumFor(sums, "Tolga-Player-Win.exe"), sum);
    CHECK(releasecheck::sumFor(sums, "Tolga-Player-Win").empty());
    CHECK_EQ(releasecheck::sumFor(std::string(128, 'A') + " *x.zip\r\n", "x.zip"), std::string(128, 'a'));

    std::printf("a good download\n");
    CHECK(releasecheck::checkFile(file, "Tolga-Player-Win.exe", sums, sig, pub, e));

    std::printf("what is refused\n");
    std::string bad = sums;
    bad[5] = bad[5] == '0' ? '1' : '0';
    e.clear();
    CHECK(!releasecheck::checkFile(file, "Tolga-Player-Win.exe", bad, sig, pub, e));   // the list changed
    CHECK(e.find("signed") != std::string::npos);
    std::string badSig = sig;
    badSig[10] ^= 1;
    CHECK(!releasecheck::checkFile(file, "Tolga-Player-Win.exe", sums, badSig, pub, e));
    uint8_t seed2[32], sk2[64], pk2[32];
    for (int i = 0; i < 32; ++i) seed2[i] = uint8_t(100 + i);
    crypto_ed25519_key_pair(sk2, pk2, seed2);
    CHECK(!releasecheck::checkFile(file, "Tolga-Player-Win.exe", sums, sign(sk2, sums), pub, e));   // another key
    CHECK(!releasecheck::checkFile(file, "Tolga-Player-Win.exe", sums, sig.substr(0, 63), pub, e));
    CHECK(!releasecheck::checkFile(file, "Tolga-Player-Win.exe", sums, sig, "", e));   // no key in the build
    e.clear();
    CHECK(!releasecheck::checkFile(file, "Tolga-Player-Linux.AppImage", sums, sig, pub, e));   // not listed
    CHECK(e.find("has no") != std::string::npos);
    {
        std::fstream f(file, std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(1000);
        f.put('x');
    }
    e.clear();
    CHECK(!releasecheck::checkFile(file, "Tolga-Player-Win.exe", sums, sig, pub, e));   // the file changed
    CHECK(e.find("isn't the file") != std::string::npos);

    fs::remove_all(dir);
    return finish("test_releasecheck");
}
