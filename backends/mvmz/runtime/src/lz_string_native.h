#pragma once
// Exact native C++ implementation of RPG Maker MV's LZString 1.3.3
// compressToBase64 / decompressFromBase64 (16-bit code-unit bit packing
// + standard Base64 framing). Byte-for-byte compatible with lz-string.js.

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lz_native {

static inline void utf8ToUtf16(const char *s, size_t len, std::u16string &out) {
    out.clear();
    out.reserve(len);
    size_t i = 0;
    while (i < len) {
        const uint8_t c = (uint8_t)s[i];
        if (c < 0x80u) {
            out.push_back((char16_t)c);
            ++i;
        } else if ((c & 0xE0u) == 0xC0u && i + 1 < len) {
            const uint32_t cp = ((uint32_t)(c & 0x1Fu) << 6) |
                                ((uint32_t)((uint8_t)s[i + 1] & 0x3Fu));
            out.push_back((char16_t)cp);
            i += 2;
        } else if ((c & 0xF0u) == 0xE0u && i + 2 < len) {
            const uint32_t cp = ((uint32_t)(c & 0x0Fu) << 12) |
                                ((uint32_t)((uint8_t)s[i + 1] & 0x3Fu) << 6) |
                                ((uint32_t)((uint8_t)s[i + 2] & 0x3Fu));
            out.push_back((char16_t)cp);
            i += 3;
        } else if ((c & 0xF8u) == 0xF0u && i + 3 < len) {
            uint32_t cp = ((uint32_t)(c & 0x07u) << 18) |
                          ((uint32_t)((uint8_t)s[i + 1] & 0x3Fu) << 12) |
                          ((uint32_t)((uint8_t)s[i + 2] & 0x3Fu) << 6) |
                          ((uint32_t)((uint8_t)s[i + 3] & 0x3Fu));
            cp -= 0x10000u;
            out.push_back((char16_t)(0xD800u + (cp >> 10)));
            out.push_back((char16_t)(0xDC00u + (cp & 0x3FFu)));
            i += 4;
        } else {
            out.push_back((char16_t)c);
            ++i;
        }
    }
}

static inline void utf16ToUtf8(const std::u16string &in, std::string &out) {
    out.clear();
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        uint32_t cp = (uint16_t)in[i];
        if (cp >= 0xD800u && cp <= 0xDBFFu && i + 1 < in.size()) {
            const uint32_t lo = (uint16_t)in[i + 1];
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                ++i;
            }
        }
        if (cp < 0x80u) {
            out.push_back((char)cp);
        } else if (cp < 0x800u) {
            out.push_back((char)(0xC0u | (cp >> 6)));
            out.push_back((char)(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back((char)(0xE0u | (cp >> 12)));
            out.push_back((char)(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back((char)(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back((char)(0xF0u | (cp >> 18)));
            out.push_back((char)(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back((char)(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back((char)(0x80u | (cp & 0x3Fu)));
        }
    }
}

static inline std::vector<uint16_t> compressU16(const std::u16string &input) {
    std::vector<uint16_t> out;
    out.reserve(input.size() / 2 + 16);

    std::unordered_map<std::u16string, uint32_t> dict;
    std::unordered_set<std::u16string> dictToCreate;
    dict.reserve(4096);
    dictToCreate.reserve(256);

    uint32_t enlargeIn = 2;
    uint32_t dictSize = 3;
    int numBits = 2;
    uint32_t dataVal = 0;
    int dataPos = 0;

    auto writeBits = [&](uint32_t value, int count) {
        for (int i = 0; i < count; ++i) {
            dataVal = (dataVal << 1) | (value & 1u);
            if (dataPos == 15) {
                dataPos = 0;
                out.push_back((uint16_t)dataVal);
                dataVal = 0;
            } else {
                ++dataPos;
            }
            value >>= 1;
        }
    };

    auto emitWord = [&](const std::u16string &w) {
        if (dictToCreate.count(w)) {
            const uint32_t ch = (uint16_t)w[0];
            if (ch < 256u) {
                writeBits(0u, numBits);
                writeBits(ch, 8);
            } else {
                writeBits(1u, numBits);
                writeBits(ch, 16);
            }
            if (--enlargeIn == 0u) {
                enlargeIn = 1u << numBits;
                ++numBits;
            }
            dictToCreate.erase(w);
        } else {
            writeBits(dict[w], numBits);
        }
        if (--enlargeIn == 0u) {
            enlargeIn = 1u << numBits;
            ++numBits;
        }
    };

    std::u16string w;
    std::u16string wc;
    std::u16string cStr(1, u'\0');

    for (size_t i = 0; i < input.size(); ++i) {
        cStr[0] = input[i];
        if (dict.find(cStr) == dict.end()) {
            dict.emplace(cStr, dictSize++);
            dictToCreate.insert(cStr);
        }
        wc = w;
        wc.push_back(input[i]);
        if (dict.find(wc) != dict.end()) {
            w = std::move(wc);
        } else {
            emitWord(w);
            dict.emplace(std::move(wc), dictSize++);
            w = cStr;
        }
    }
    if (!w.empty()) {
        emitWord(w);
    }

    // Mark end of stream (token 2).
    writeBits(2u, numBits);

    // Flush the final 16-bit word with trailing zero bits.
    for (;;) {
        dataVal <<= 1;
        if (dataPos == 15) {
            out.push_back((uint16_t)dataVal);
            break;
        }
        ++dataPos;
    }
    return out;
}

static inline std::string compressToBase64(const char *utf8, size_t len) {
    std::u16string u16;
    if (utf8 && len > 0) utf8ToUtf16(utf8, len, u16);
    const std::vector<uint16_t> words = compressU16(u16);
    if (words.empty()) return std::string();

    static const char kB64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=";
    const size_t nBytes = words.size() * 2;
    std::string res;
    res.reserve(((nBytes + 2) / 3) * 4);

    auto byteAt = [&](size_t idx) -> int {
        if (idx >= nBytes) return -1;
        const uint16_t w = words[idx >> 1];
        return (idx & 1u) == 0u ? (int)(w >> 8) : (int)(w & 0xFFu);
    };

    for (size_t i = 0; i < nBytes; i += 3) {
        const int b0 = byteAt(i);
        const int b1 = byteAt(i + 1);
        const int b2 = byteAt(i + 2);
        const int e0 = b0 >> 2;
        const int e1 = ((b0 & 3) << 4) | ((b1 >= 0 ? b1 : 0) >> 4);
        const int e2 = (b1 < 0) ? 64 : (((b1 & 15) << 2) | ((b2 >= 0 ? b2 : 0) >> 6));
        const int e3 = (b1 < 0 || b2 < 0) ? 64 : (b2 & 63);
        res.push_back(kB64[e0]);
        res.push_back(kB64[e1]);
        res.push_back(kB64[e2]);
        res.push_back(kB64[e3]);
    }
    return res;
}

static inline bool decompressFromBase64(const char *b64, size_t len, std::string &outUtf8) {
    outUtf8.clear();
    if (!b64 || len == 0) return true;

    static int8_t rev[256];
    static bool revInit = false;
    if (!revInit) {
        for (int i = 0; i < 256; ++i) rev[i] = -1;
        static const char kB64[] =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=";
        for (int i = 0; i < 65; ++i) rev[(uint8_t)kB64[i]] = (int8_t)i;
        revInit = true;
    }

    // Collect valid base64 symbols (matches LZString 1.3.3 stripping non-b64 chars).
    std::vector<uint8_t> syms;
    syms.reserve(len);
    for (size_t i = 0; i < len; ++i) {
        const int8_t v = rev[(uint8_t)b64[i]];
        if (v >= 0) syms.push_back((uint8_t)v);
    }
    if (syms.empty()) return true;

    // Decode directly from the 6-bit Base64 stream (works identically for both
    // LZString 1.3.3 and 1.4.4 Base64 payloads, because both pack the exact same
    // bitstream MSB-first into big-endian bytes -> 6-bit Base64 groups).
    size_t symLen = syms.size();
    while (symLen > 0 && syms[symLen - 1] == 64) --symLen;
    if (symLen == 0) return true;

    uint32_t dataVal = syms[0];
    uint32_t dataPos = 32u;
    size_t dataIdx = 1;

    auto readBits = [&](uint32_t maxPower) -> uint32_t {
        uint32_t bits = 0;
        uint32_t power = 1;
        while (power != maxPower) {
            const uint32_t resb = dataVal & dataPos;
            dataPos >>= 1;
            if (dataPos == 0u) {
                dataPos = 32u;
                dataVal = (dataIdx < symLen) ? syms[dataIdx++] : 0u;
                if (dataIdx > symLen + 1) dataIdx = symLen + 1;
            }
            if (resb != 0u) bits |= power;
            power <<= 1;
        }
        return bits;
    };

    std::vector<std::u16string> dict;
    dict.reserve(4096);
    dict.resize(4);

    uint32_t enlargeIn = 4;
    uint32_t dictSize = 4;
    int numBits = 3;

    const uint32_t first = readBits(4u);
    char16_t firstCh = 0;
    if (first == 0u) firstCh = (char16_t)readBits(256u);
    else if (first == 1u) firstCh = (char16_t)readBits(65536u);
    else if (first == 2u) return true;
    else return false;

    dict[3] = std::u16string(1, firstCh);
    std::u16string w = dict[3];
    std::u16string result;
    result.reserve(len * 4);
    result.append(w);

    for (;;) {
        if (dataIdx > symLen) return false;
        uint32_t c = readBits(1u << numBits);
        if (c == 0u) {
            const char16_t ch = (char16_t)readBits(256u);
            dict.push_back(std::u16string(1, ch));
            c = dictSize++;
            --enlargeIn;
        } else if (c == 1u) {
            const char16_t ch = (char16_t)readBits(65536u);
            dict.push_back(std::u16string(1, ch));
            c = dictSize++;
            --enlargeIn;
        } else if (c == 2u) {
            utf16ToUtf8(result, outUtf8);
            return true;
        }

        if (enlargeIn == 0u) {
            enlargeIn = 1u << numBits;
            ++numBits;
        }

        std::u16string entry;
        if (c < dict.size() && c >= 3u) {
            entry = dict[c];
        } else if (c == dictSize) {
            entry = w;
            entry.push_back(w[0]);
        } else {
            return false;
        }

        result.append(entry);
        std::u16string nextEntry = w;
        nextEntry.push_back(entry[0]);
        dict.push_back(std::move(nextEntry));
        ++dictSize;
        --enlargeIn;
        w = std::move(entry);
        if (enlargeIn == 0u) {
            enlargeIn = 1u << numBits;
            ++numBits;
        }
    }
}

} // namespace lz_native
