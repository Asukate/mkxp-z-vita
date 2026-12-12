// Host harness for original WMV files and small ASF fixtures. No SDL/GL needed.
#include "wmv-decoder.h"
#include "wmv-yuv.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using hardrpg::playWmv;

static void checkRgba() {
    // BT.601 limited-range black, white, red, green, blue, then saturated blue.
    // Exercise a full 16-pixel block and a single-pixel tail with guard bytes.
    const uint8_t y[] = {16,235,81,81,145,145,41,41,255,255,16,235,81,81,145,145,41};
    const uint8_t u[] = {128,90,54,240,255,128,90,54,240};
    const uint8_t v[] = {128,240,34,110,128,128,240,34,110};
    uint8_t out[sizeof(y)*4 + 2] = {};
    hardrpg::wmvRgba(out + 1, y, u, v, sizeof(y));
    assert(out[0] == 0 && out[sizeof(out)-1] == 0);
    for (size_t i = 0; i < sizeof(y); ++i) {
        const uint8_t *p = out + 1 + 4*i;
        assert(p[3] == 255);
        if (y[i] == 255) {
            assert(p[2] == 255); // blue sum can overflow signed 16-bit on NEON
            continue;
        }
        assert(std::abs(p[0] - (y[i] == 235 || y[i] == 81 ? 255 : 0)) <= 3);
        assert(std::abs(p[1] - (y[i] == 235 || y[i] == 145 ? 255 : 0)) <= 3);
        assert(std::abs(p[2] - (y[i] == 235 || y[i] == 41 ? 255 : 0)) <= 3);
    }
}

struct TestMovie : hardrpg::WmvSink {
    FILE *file;
    int clock = 0, skipAt = -1, width = 0, height = 0, peak = 0, pictures = 0;
    int samples = 0, firstStall = 0, frameCost = 0;
    uint32_t firstHash = 0;
    bool changed = false, sameChannels = true;

    explicit TestMovie(const char *path) : file(fopen(path, "rb")) { assert(file); }
    ~TestMovie() { fclose(file); }
    int read(uint8_t *dst, int n) override { return fread(dst, 1, n, file); }
    bool cancelled() override { return skipAt >= 0 && clock >= skipAt; }
    int elapsedMs() override { return clock; }
    void wait(int ms) override { assert(ms <= 8 && ms > 0); clock += ms; }
    void picture(uint8_t *rgba, int w, int h) override {
        assert(w > 0 && h > 0 && (!pictures || (width == w && height == h)));
        width = w;
        height = h;
        uint32_t hash = 0;
        for (int i = 0; i < w*h*4; i += 68) {
            assert(rgba[i+3] == 255);
            hash = hash * 31 + rgba[i] + 256u*rgba[i+1] + 65536u*rgba[i+2];
        }
        if (!pictures++) {
            firstHash = hash;
            clock += firstStall;
        }
        changed |= hash != firstHash;
        clock += frameCost;
    }
    void sound(const int16_t *data, int count) override {
        assert(count > 0);
        samples += count;
        for (int i = 0; i < count*2; i += 2) {
            sameChannels &= data[i] == data[i+1];
            peak = std::max(peak, std::max(std::abs(int(data[i])), std::abs(int(data[i+1]))));
        }
    }
};

int main(int argc, char **argv) {
    assert(argc == 3 || argc == 7);
    checkRgba();
    TestMovie movie(argv[1]);
    const auto r = playWmv(movie);
    printf("%s %dx%d pictures=%d dropped=%d last_ms=%d stereo_frames=%d peak=%d error=%s\n",
           argv[1], movie.width, movie.height, r.pictures, r.dropped, movie.clock,
           r.samples, movie.peak, r.error ? r.error : "none");
    assert(r.pictures == movie.pictures && r.samples == movie.samples);
    if (!strcmp(argv[2], "x")) return r.error && !r.skipped && !r.pictures ? 0 : 1;
    assert(!r.error && !r.skipped && !r.dropped && r.pictures >= 5 && movie.clock > 100);
    assert(movie.changed);
    if (!strcmp(argv[2], "silent")) {
        assert(!r.samples);
    } else {
        assert(r.samples > 0 && movie.peak > 0);
    }
    if (argc == 7) {
        assert(movie.width == atoi(argv[3]) && movie.height == atoi(argv[4]));
        assert(r.pictures == atoi(argv[5]) && r.samples == atoi(argv[6]));
    }

    TestMovie skip(argv[1]);
    skip.skipAt = 100;
    const auto stopped = playWmv(skip);
    assert(stopped.skipped && !stopped.error && stopped.pictures < r.pictures);
    assert(skip.clock >= skip.skipAt && skip.clock <= skip.skipAt + 8);

    if (!strcmp(argv[2], "mono")) {
        assert(movie.sameChannels && movie.clock == 1960);
        // Half a second lost at startup must not shift the whole movie later.
        TestMovie late(argv[1]);
        late.firstStall = 500;
        const auto caught = playWmv(late);
        assert(!caught.error && !caught.skipped && caught.dropped > 0);
        assert(caught.pictures + caught.dropped == r.pictures && late.clock == movie.clock);
        assert(caught.samples == r.samples);

        // Even if presentation never catches up, two drops must force a picture.
        TestMovie slow(argv[1]);
        slow.frameCost = 200;
        const auto behind = playWmv(slow);
        assert(!behind.error && !behind.skipped && behind.dropped > 0);
        assert(behind.pictures + behind.dropped == r.pictures);
        assert(behind.pictures == (r.pictures + 2) / 3 && behind.samples == r.samples);
        printf("catch-up dropped=%d recovered_ms=%d sustained pictures=%d dropped=%d\n",
               caught.dropped, late.clock, behind.pictures, behind.dropped);
    }
}
