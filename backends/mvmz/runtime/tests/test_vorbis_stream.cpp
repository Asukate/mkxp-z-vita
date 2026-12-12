// Supply a game root and one or more relative paths. No output files are created.
#include "host_fs.h"
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>

using Decoder = std::unique_ptr<stb_vorbis, decltype(&stb_vorbis_close)>;
using Clock = std::chrono::steady_clock;

static void test(const char *path) {
    size_t fileSize = 0;
    std::vector<uint8_t> bytes;
    assert(host::readVorbisStreamMemory(path, 64u << 20, &bytes, &fileSize));
    Decoder expected(stb_vorbis_open_memory(bytes.data(), bytes.size(), nullptr, nullptr),
                     stb_vorbis_close);
    assert(expected);
    // The worker must use the snapshot, not the process-wide current key.
    host::VorbisOpen bg;
    assert(bg.capture(path));
    std::thread worker([&] { bg.open(1536u << 10); });
    worker.join();
    assert(bg.sourceBytes == fileSize && bg.decoder);
    if (fileSize <= (1536u << 10)) assert(bg.memory == bytes);
    else assert(bg.memory.empty());
    assert(stb_vorbis_stream_length_in_samples(bg.decoder) ==
           stb_vorbis_stream_length_in_samples(expected.get()));
    std::array<short, 4096> probe, refProbe;
    int nProbe = stb_vorbis_get_samples_short_interleaved(bg.decoder, 2, probe.data(), probe.size());
    assert(nProbe && nProbe == stb_vorbis_get_samples_short_interleaved(
               expected.get(), 2, refProbe.data(), refProbe.size()));
    assert(std::equal(probe.begin(), probe.begin() + 2*nProbe, refProbe.begin()));
    assert(stb_vorbis_seek_start(expected.get()));
    const auto start = Clock::now();
    Decoder actual(host::openVorbisStream(path, fileSize), stb_vorbis_close);
    assert(actual);
    const unsigned length = stb_vorbis_stream_length_in_samples(actual.get());
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        Clock::now() - start).count();
    assert(length && length == stb_vorbis_stream_length_in_samples(expected.get()));
    auto info = stb_vorbis_get_info(actual.get());
    auto ref = stb_vorbis_get_info(expected.get());
    assert(info.channels == ref.channels && info.sample_rate == ref.sample_rate);
    const auto a = stb_vorbis_get_comment(actual.get());
    const auto b = stb_vorbis_get_comment(expected.get());
    assert(a.comment_list_length == b.comment_list_length);
    for (int i = 0; i < a.comment_list_length; ++i)
        assert(std::strcmp(a.comment_list[i], b.comment_list[i]) == 0);
    std::array<short, 4096> block, other;
    const auto compare = [&](){
        const int n = stb_vorbis_get_samples_short_interleaved(actual.get(), 2,
                                                               block.data(), block.size());
        assert(n == stb_vorbis_get_samples_short_interleaved(expected.get(), 2,
                                                            other.data(), other.size()));
        assert(std::equal(block.begin(), block.begin() + n*2, other.begin()));
        return n;
    };
    unsigned frames = 0;
    while (int n = compare()) frames += n;
    assert(frames == length);
    for (unsigned pos : {0u, length/2, length - 1, length/4, 0u}) {
        int ok = stb_vorbis_seek(actual.get(), pos);
        assert(stb_vorbis_seek(expected.get(), pos) == ok && ok);
        for (int i = 0; i < 5; ++i) compare();
    }
    printf("%s %u samples, %u Hz, %lld us to open and count, PCM and seeks match\n",
           path, length, info.sample_rate, (long long)elapsed);
}

int main(int argc, char **argv) {
    assert(argc >= 3);
    host::hostimpl::setGameRoot(argv[1]);
    assert(!host::openVorbisStream("missing.ogg", 500));
    assert(!host::openVorbisStream(argv[2], 16));
    for (int i = 2; i < argc; ++i) test(argv[i]);
    // A queued request owns its key, even if another game changes the key.
    host::VorbisOpen queued;
    assert(queued.capture(argv[2]));
    host::setEncryptionKeyHex("112233445566778899aabbccddeeff00");
    host::hostimpl::setGameRoot("unused-after-capture");
    queued.open(0);
    assert(queued.decoder && stb_vorbis_stream_length_in_samples(queued.decoder));
}
