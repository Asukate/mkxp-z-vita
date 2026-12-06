#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace hrpg_crypto {

// Standard FIPS-197 AES-128/192/256 + 128-bit big-endian CTR mode.
// Zero external dependencies; used by jsbridge for Node crypto.createDecipheriv/createCipheriv.
class AesCtr {
public:
    bool init(const uint8_t *key, size_t keyLen, const uint8_t iv[16]) {
        if (keyLen == 16) { nr_ = 10; nk_ = 4; }
        else if (keyLen == 24) { nr_ = 12; nk_ = 6; }
        else if (keyLen == 32) { nr_ = 14; nk_ = 8; }
        else return false;

        keyExpansion(key);
        std::memcpy(counter_, iv, 16);
        ksUsed_ = 16; // force keystream block generation on first byte
        return true;
    }

    // Encrypts or decrypts `len` bytes from `in` into `out` (in-place allowed).
    // Preserves counter + partial keystream offset across streaming update() calls.
    void crypt(const uint8_t *in, uint8_t *out, size_t len) {
        size_t i = 0;
        while (i < len) {
            if (ksUsed_ == 16) {
                encryptBlock(counter_, ks_);
                incCounter();
                ksUsed_ = 0;
            }
            const size_t avail = 16 - ksUsed_;
            const size_t take = (len - i) < avail ? (len - i) : avail;
            for (size_t k = 0; k < take; ++k)
                out[i + k] = in[i + k] ^ ks_[ksUsed_ + k];
            ksUsed_ += take;
            i += take;
        }
    }

    // Export / restore streaming state (counter[16] + ks[16] + ksUsed[1] = 33 bytes).
    void saveState(uint8_t state[33]) const {
        std::memcpy(state, counter_, 16);
        std::memcpy(state + 16, ks_, 16);
        state[32] = static_cast<uint8_t>(ksUsed_);
    }

    bool loadState(const uint8_t *key, size_t keyLen, const uint8_t state[33]) {
        if (!init(key, keyLen, state)) return false;
        std::memcpy(ks_, state + 16, 16);
        ksUsed_ = state[32] <= 16 ? state[32] : 16;
        return true;
    }

private:
    int nr_ = 14;
    int nk_ = 8;
    uint32_t rk_[60]{};
    uint8_t counter_[16]{};
    uint8_t ks_[16]{};
    size_t ksUsed_ = 16;

    static const uint8_t *sbox() {
        static const uint8_t kSbox[256] = {
            0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
            0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
            0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
            0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
            0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
            0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
            0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
            0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
            0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
            0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
            0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
            0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
            0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
            0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
            0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
            0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
        };
        return kSbox;
    }

    static inline uint32_t subWord(uint32_t w) {
        const uint8_t *s = sbox();
        return (uint32_t(s[(w >> 24) & 0xff]) << 24) |
               (uint32_t(s[(w >> 16) & 0xff]) << 16) |
               (uint32_t(s[(w >> 8) & 0xff]) << 8) |
               uint32_t(s[w & 0xff]);
    }

    static inline uint32_t rotWord(uint32_t w) { return (w << 8) | (w >> 24); }

    static inline uint8_t xtime(uint8_t x) {
        return static_cast<uint8_t>((x << 1) ^ ((x & 0x80) ? 0x1b : 0x00));
    }

    void keyExpansion(const uint8_t *key) {
        static const uint32_t rcon[11] = {
            0x00000000u, 0x01000000u, 0x02000000u, 0x04000000u, 0x08000000u,
            0x10000000u, 0x20000000u, 0x40000000u, 0x80000000u, 0x1b000000u, 0x36000000u
        };
        for (int i = 0; i < nk_; ++i) {
            rk_[i] = (uint32_t(key[4 * i]) << 24) | (uint32_t(key[4 * i + 1]) << 16) |
                     (uint32_t(key[4 * i + 2]) << 8) | uint32_t(key[4 * i + 3]);
        }
        const int total = 4 * (nr_ + 1);
        for (int i = nk_; i < total; ++i) {
            uint32_t temp = rk_[i - 1];
            if (i % nk_ == 0)
                temp = subWord(rotWord(temp)) ^ rcon[i / nk_];
            else if (nk_ > 6 && (i % nk_) == 4)
                temp = subWord(temp);
            rk_[i] = rk_[i - nk_] ^ temp;
        }
    }

    void addRoundKey(uint8_t s[16], int round) const {
        for (int c = 0; c < 4; ++c) {
            const uint32_t w = rk_[round * 4 + c];
            s[4 * c + 0] ^= uint8_t(w >> 24);
            s[4 * c + 1] ^= uint8_t(w >> 16);
            s[4 * c + 2] ^= uint8_t(w >> 8);
            s[4 * c + 3] ^= uint8_t(w);
        }
    }

    void encryptBlock(const uint8_t in[16], uint8_t out[16]) const {
        const uint8_t *sb = sbox();
        uint8_t s[16];
        std::memcpy(s, in, 16);
        addRoundKey(s, 0);

        for (int round = 1; round <= nr_; ++round) {
            // SubBytes
            for (int i = 0; i < 16; ++i) s[i] = sb[s[i]];
            // ShiftRows (column-major state)
            uint8_t t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
            t = s[2]; s[2] = s[10]; s[10] = t;
            t = s[6]; s[6] = s[14]; s[14] = t;
            t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;
            // MixColumns (skipped on final round)
            if (round < nr_) {
                for (int c = 0; c < 4; ++c) {
                    const int i = 4 * c;
                    const uint8_t a0 = s[i], a1 = s[i + 1], a2 = s[i + 2], a3 = s[i + 3];
                    const uint8_t xo = a0 ^ a1 ^ a2 ^ a3;
                    s[i + 0] ^= xo ^ xtime(a0 ^ a1);
                    s[i + 1] ^= xo ^ xtime(a1 ^ a2);
                    s[i + 2] ^= xo ^ xtime(a2 ^ a3);
                    s[i + 3] ^= xo ^ xtime(a3 ^ a0);
                }
            }
            addRoundKey(s, round);
        }
        std::memcpy(out, s, 16);
    }

    void incCounter() {
        for (int i = 15; i >= 0; --i) {
            if (++counter_[i] != 0) break;
        }
    }
};

} // namespace hrpg_crypto
