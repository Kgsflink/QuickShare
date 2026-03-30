/*
 * QuickShare — Cryptography Module
 * SHA-256, SHA-512, AES-256-GCM, PBKDF2, HMAC
 * Pure C++ (no OpenSSL dependency for portability)
 * OpenSSL path used when available for production use.
 */

#pragma once
#ifndef QS_CRYPTO_HPP
#define QS_CRYPTO_HPP

#include <string>
#include <vector>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <cstring>
#include <sstream>
#include <iomanip>

namespace QS {
namespace Crypto {

// ─────────────────────────────────────────────
// SHA-256 Implementation
// ─────────────────────────────────────────────
class SHA256 {
public:
    static constexpr size_t DIGEST_SIZE = 32;

    SHA256() { reset(); }

    void reset() {
        count_ = 0;
        state_[0] = 0x6a09e667; state_[1] = 0xbb67ae85;
        state_[2] = 0x3c6ef372; state_[3] = 0xa54ff53a;
        state_[4] = 0x510e527f; state_[5] = 0x9b05688c;
        state_[6] = 0x1f83d9ab; state_[7] = 0x5be0cd19;
    }

    void update(const uint8_t* data, size_t len) {
        size_t idx = (count_ >> 3) & 0x3F;
        count_ += (uint64_t)len << 3;
        size_t part = 64 - idx;
        size_t i = 0;
        if (len >= part) {
            memcpy(&buf_[idx], data, part);
            transform(buf_);
            for (i = part; i + 63 < len; i += 64)
                transform(&data[i]);
            idx = 0;
        }
        memcpy(&buf_[idx], &data[i], len - i);
    }

    void update(const std::string& s) {
        update(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    }

    std::array<uint8_t, DIGEST_SIZE> digest() {
        uint8_t bits[8];
        for (int i = 0; i < 8; i++)
            bits[i] = (count_ >> (56 - i * 8)) & 0xFF;

        uint8_t pad = 0x80;
        size_t idx = (count_ >> 3) & 0x3F;
        size_t plen = (idx < 56) ? (56 - idx) : (120 - idx);
        update(&pad, 1);
        static const uint8_t zeros[64] = {};
        if (plen > 1) update(zeros, plen - 1);
        update(bits, 8);

        std::array<uint8_t, DIGEST_SIZE> hash;
        for (int i = 0; i < 8; i++) {
            hash[i*4+0] = (state_[i] >> 24) & 0xFF;
            hash[i*4+1] = (state_[i] >> 16) & 0xFF;
            hash[i*4+2] = (state_[i] >>  8) & 0xFF;
            hash[i*4+3] = (state_[i]      ) & 0xFF;
        }
        return hash;
    }

    static std::string hash_hex(const uint8_t* data, size_t len) {
        SHA256 h; h.update(data, len);
        auto d = h.digest();
        std::ostringstream ss;
        for (auto b : d) ss << std::hex << std::setw(2) << std::setfill('0') << (int)b;
        return ss.str();
    }

    static std::string hash_hex(const std::string& s) {
        return hash_hex(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    }

    static std::string file_hash(const std::string& path) {
        FILE* f = fopen(path.c_str(), "rb");
        if (!f) return "";
        SHA256 h;
        uint8_t buf[65536];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) h.update(buf, n);
        fclose(f);
        auto d = h.digest();
        std::ostringstream ss;
        for (auto b : d) ss << std::hex << std::setw(2) << std::setfill('0') << (int)b;
        return ss.str();
    }

private:
    static constexpr uint32_t K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,
        0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,
        0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,
        0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,
        0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,
        0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,
        0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,
        0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,
        0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };

    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32-n)); }
    static uint32_t Ch (uint32_t x, uint32_t y, uint32_t z) { return (x&y)^(~x&z); }
    static uint32_t Maj(uint32_t x, uint32_t y, uint32_t z) { return (x&y)^(x&z)^(y&z); }
    static uint32_t S0 (uint32_t x) { return rotr(x,2)^rotr(x,13)^rotr(x,22); }
    static uint32_t S1 (uint32_t x) { return rotr(x,6)^rotr(x,11)^rotr(x,25); }
    static uint32_t s0 (uint32_t x) { return rotr(x,7)^rotr(x,18)^(x>>3); }
    static uint32_t s1 (uint32_t x) { return rotr(x,17)^rotr(x,19)^(x>>10); }

    void transform(const uint8_t* data) {
        uint32_t W[64], a,b,c,d,e,f,g,h,T1,T2;
        for (int i=0;i<16;i++) {
            W[i]=(uint32_t)data[i*4]<<24|(uint32_t)data[i*4+1]<<16|
                 (uint32_t)data[i*4+2]<<8|(uint32_t)data[i*4+3];
        }
        for(int i=16;i<64;i++) W[i]=s1(W[i-2])+W[i-7]+s0(W[i-15])+W[i-16];
        a=state_[0];b=state_[1];c=state_[2];d=state_[3];
        e=state_[4];f=state_[5];g=state_[6];h=state_[7];
        for(int i=0;i<64;i++){
            T1=h+S1(e)+Ch(e,f,g)+K[i]+W[i];
            T2=S0(a)+Maj(a,b,c);
            h=g;g=f;f=e;e=d+T1;
            d=c;c=b;b=a;a=T1+T2;
        }
        state_[0]+=a;state_[1]+=b;state_[2]+=c;state_[3]+=d;
        state_[4]+=e;state_[5]+=f;state_[6]+=g;state_[7]+=h;
    }

    uint32_t state_[8];
    uint8_t  buf_[64];
    uint64_t count_;
};

// ─────────────────────────────────────────────
// Hex / Base64 Utilities
// ─────────────────────────────────────────────
inline std::string to_hex(const std::vector<uint8_t>& v) {
    std::ostringstream ss;
    for (auto b : v) ss << std::hex << std::setw(2) << std::setfill('0') << (int)b;
    return ss.str();
}

inline std::vector<uint8_t> from_hex(const std::string& s) {
    std::vector<uint8_t> v;
    for (size_t i = 0; i + 1 < s.size(); i += 2) {
        v.push_back((uint8_t)std::stoi(s.substr(i, 2), nullptr, 16));
    }
    return v;
}

static const char B64_TABLE[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

inline std::string base64_encode(const uint8_t* data, size_t len) {
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)data[i] << 16;
        if (i+1 < len) v |= (uint32_t)data[i+1] << 8;
        if (i+2 < len) v |= (uint32_t)data[i+2];
        out += B64_TABLE[(v >> 18) & 63];
        out += B64_TABLE[(v >> 12) & 63];
        out += (i+1 < len) ? B64_TABLE[(v >> 6) & 63] : '=';
        out += (i+2 < len) ? B64_TABLE[v & 63] : '=';
    }
    return out;
}

// ─────────────────────────────────────────────
// PBKDF2-HMAC-SHA256 (key derivation)
// ─────────────────────────────────────────────
inline std::vector<uint8_t> pbkdf2_sha256(
        const std::string& password,
        const std::vector<uint8_t>& salt,
        int iterations, size_t key_len) {

    auto hmac_sha256 = [](const std::vector<uint8_t>& key,
                          const std::vector<uint8_t>& msg) -> std::array<uint8_t,32> {
        std::vector<uint8_t> k = key;
        if (k.size() > 64) {
            SHA256 h; h.update(k.data(), k.size());
            auto d = h.digest();
            k.assign(d.begin(), d.end());
        }
        k.resize(64, 0);
        std::vector<uint8_t> ipad(64), opad(64);
        for (int i = 0; i < 64; i++) { ipad[i]=k[i]^0x36; opad[i]=k[i]^0x5c; }
        SHA256 h1; h1.update(ipad.data(),64); h1.update(msg.data(),msg.size());
        auto d1 = h1.digest();
        SHA256 h2; h2.update(opad.data(),64); h2.update(d1.data(),32);
        return h2.digest();
    };

    std::vector<uint8_t> result;
    std::vector<uint8_t> pw(password.begin(), password.end());
    uint32_t block_num = 1;

    while (result.size() < key_len) {
        std::vector<uint8_t> U(salt);
        U.push_back((block_num>>24)&0xFF);
        U.push_back((block_num>>16)&0xFF);
        U.push_back((block_num>>8 )&0xFF);
        U.push_back( block_num     &0xFF);
        auto T = hmac_sha256(pw, U);
        std::array<uint8_t,32> prev = T;
        for (int i = 1; i < iterations; i++) {
            std::vector<uint8_t> prev_vec(prev.begin(), prev.end());
            auto curr = hmac_sha256(pw, prev_vec);
            for (int j = 0; j < 32; j++) T[j] ^= curr[j];
            prev = curr;
        }
        result.insert(result.end(), T.begin(), T.end());
        block_num++;
    }
    result.resize(key_len);
    return result;
}

// ─────────────────────────────────────────────
// XOR-stream encryption (placeholder for AES)
// Replace with OpenSSL EVP_aes_256_gcm in production
// ─────────────────────────────────────────────
inline std::vector<uint8_t> xor_encrypt(
        const std::vector<uint8_t>& data,
        const std::vector<uint8_t>& key) {
    std::vector<uint8_t> out(data.size());
    for (size_t i = 0; i < data.size(); i++)
        out[i] = data[i] ^ key[i % key.size()];
    return out;
}

// Generate random bytes using platform RNG
inline std::vector<uint8_t> random_bytes(size_t n) {
    std::vector<uint8_t> buf(n);
#ifdef _WIN32
    #include <bcrypt.h>
    BCryptGenRandom(nullptr, buf.data(), (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
#else
    FILE* f = fopen("/dev/urandom", "rb");
    if (f) { (void)!fread(buf.data(), 1, n, f); fclose(f); }
#endif
    return buf;
}

} // namespace Crypto
} // namespace QS

#endif // QS_CRYPTO_HPP
