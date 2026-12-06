#include "../src/aes_ctr.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
#include <zlib.h>

static void hexToBytes(const char *hex, std::vector<uint8_t> &out) {
    size_t n = std::strlen(hex) / 2;
    out.resize(n);
    for (size_t i = 0; i < n; ++i) {
        unsigned v = 0;
        std::sscanf(hex + i * 2, "%2x", &v);
        out[i] = static_cast<uint8_t>(v);
    }
}

int main() {
    // 1. NIST SP 800-38A F.5.5 AES-256-CTR test vector
    std::vector<uint8_t> key, iv, pt, expectedCt;
    hexToBytes("603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4", key);
    hexToBytes("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff", iv);
    hexToBytes("6bc1bee22e409f96e93d7e117393172a"
               "ae2d8a571e03ac9c9eb76fac45af8e51"
               "30c81c46a35ce411e5fbc1191a0a52ef"
               "f69f2445df4f9b17ad2b417be66c3710", pt);
    hexToBytes("601ec313775789a5b7a7f504bbf3d228"
               "f443e3ca4d62b59aca84e990cacaf5c5"
               "2b0930daa23de94ce87017ba2d84988d"
               "dfc9c58db67aada613c2dd08457941a6", expectedCt);

    std::vector<uint8_t> ct(pt.size()), dec(pt.size());
    hrpg_crypto::AesCtr enc;
    assert(enc.init(key.data(), key.size(), iv.data()));
    enc.crypt(pt.data(), ct.data(), pt.size());
    assert(ct == expectedCt);

    // 2. Multi-chunk streaming decrypt with non-block-aligned boundaries (7 + 19 + rest)
    uint8_t state[33]{};
    std::memcpy(state, iv.data(), 16);
    state[32] = 16;
    size_t pos = 0;
    const size_t chunks[] = {7, 19, 1, 37};
    for (size_t sz : chunks) {
        hrpg_crypto::AesCtr d;
        assert(d.loadState(key.data(), key.size(), state));
        d.crypt(ct.data() + pos, dec.data() + pos, sz);
        d.saveState(state);
        pos += sz;
    }
    assert(pos == pt.size());
    assert(dec == pt);

    // 3. zlib round-trip (raw, zlib, gzip)
    const char *msg = "The Coffin of Andy and Leyley + OMORI zlib round-trip test payload!";
    const size_t msgLen = std::strlen(msg);
    for (int wbits : {15, 15 + 16, -15}) {
        z_stream ds{};
        assert(deflateInit2(&ds, Z_DEFAULT_COMPRESSION, Z_DEFLATED, wbits, 8, Z_DEFAULT_STRATEGY) == Z_OK);
        std::vector<uint8_t> comp(deflateBound(&ds, (uLong)msgLen) + 64);
        ds.next_in = (Bytef *)msg;
        ds.avail_in = (uInt)msgLen;
        ds.next_out = comp.data();
        ds.avail_out = (uInt)comp.size();
        assert(deflate(&ds, Z_FINISH) == Z_STREAM_END);
        comp.resize(ds.total_out);
        deflateEnd(&ds);

        z_stream is{};
        assert(inflateInit2(&is, wbits == -15 ? -15 : (15 + 32)) == Z_OK);
        std::vector<uint8_t> out(256);
        is.next_in = comp.data();
        is.avail_in = (uInt)comp.size();
        is.next_out = out.data();
        is.avail_out = (uInt)out.size();
        assert(inflate(&is, Z_FINISH) == Z_STREAM_END);
        out.resize(is.total_out);
        inflateEnd(&is);
        assert(out.size() == msgLen && std::memcmp(out.data(), msg, msgLen) == 0);
    }
    std::printf("PASS: AES-256-CTR NIST vector + streaming + zlib/gzip/raw round-trip\n");
    return 0;
}
