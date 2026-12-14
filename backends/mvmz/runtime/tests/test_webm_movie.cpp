// Host check for webm_movie: decodes every picture and all sound of a .webm.
//   test_webm_movie FILE.webm [frame.ppm]
// Prints counts, durations and timing; optionally writes the 30th picture
// (converted from the NV12 output) so colours and edges can be checked.
#include "webm_movie.h"

#include <chrono>
#include <cstdio>
#include <vector>

int main(int argc, char **argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: %s FILE.webm [frame.ppm]\n", argv[0]); return 2; }
    webm_movie::Info vi, ai;
    std::string why;
    webm_movie::Stream *v = webm_movie::open(argv[1], webm_movie::Kind::Video, vi, why, 2);
    if (!v) { std::printf("video: %s\n", why.c_str()); return 1; }
    const int W = (vi.width + 15) & ~15, H = (vi.height + 1) & ~1;
    std::vector<uint8_t> nv12((size_t)W * H * 3 / 2);
    auto t0 = std::chrono::steady_clock::now();
    int frames = 0;
    int64_t pts = 0, lastPts = -1;
    bool ordered = true;
    for (;;) {
        const int rc = webm_movie::nextVideo(v, nv12.data(), W, H, pts);
        if (rc < 0) { std::printf("video decode error at frame %d\n", frames); return 1; }
        if (rc == 0) break;
        if (pts <= lastPts) ordered = false;
        lastPts = pts;
        if (++frames == 30 && argc > 2) {
            FILE *o = std::fopen(argv[2], "wb");
            std::fprintf(o, "P6\n%d %d\n255\n", W, H);
            for (int y = 0; y < H; ++y)
                for (int x = 0; x < W; ++x) {
                    const double Y = nv12[(size_t)y * W + x] - 16.0;
                    const uint8_t *c = &nv12[(size_t)W * H + (size_t)(y / 2) * W + (x / 2) * 2];
                    const double U = c[0] - 128.0, V = c[1] - 128.0;
                    double rgb[3] = {1.164 * Y + 1.596 * V, 1.164 * Y - 0.392 * U - 0.813 * V, 1.164 * Y + 2.017 * U};
                    for (double d : rgb) std::fputc(d < 0 ? 0 : d > 255 ? 255 : (int)d, o);
                }
            std::fclose(o);
        }
    }
    const double vs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("video %s %dx%d (slots %dx%d) frames=%d last_pts=%lldms duration=%llums ordered=%d decode=%.2fs\n",
                vi.codec.c_str(), vi.width, vi.height, W, H, frames, (long long)lastPts,
                (unsigned long long)vi.durationMs, ordered ? 1 : 0, vs);
    // Loop check: rewind and decode the first picture again.
    if (!webm_movie::rewind(v) || webm_movie::nextVideo(v, nv12.data(), W, H, pts) != 1 || pts > 50) {
        std::printf("rewind failed (pts=%lld)\n", (long long)pts);
        return 1;
    }
    webm_movie::close(v);

    webm_movie::Stream *a = webm_movie::open(argv[1], webm_movie::Kind::Audio, ai, why);
    if (!a) { std::printf("audio: %s\n", why.c_str()); return 0; }
    std::vector<int16_t> pcm;
    long long samples = 0;
    int rate = 0, ch = 0;
    for (;;) {
        const int rc = webm_movie::nextAudio(a, pcm, rate, ch, pts);
        if (rc < 0) { std::printf("audio decode error\n"); return 1; }
        if (rc == 0) break;
        samples += (long long)pcm.size() / ch;
    }
    std::printf("audio %s rate=%d ch=%d samples=%lld = %.2fs last_pts=%lldms\n", ai.codec.c_str(), rate, ch,
                samples, rate ? (double)samples / rate : 0.0, (long long)pts);
    webm_movie::close(a);
    return 0;
}
