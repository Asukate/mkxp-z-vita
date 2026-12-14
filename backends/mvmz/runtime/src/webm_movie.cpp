// webm_movie.cpp - WebM demux and VP8/VP9/Opus/Vorbis decode (see webm_movie.h).

#include "webm_movie.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
}

#include <algorithm>
#include <cstdio>
#include <cstring>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

namespace webm_movie {

struct Stream {
    FILE *file = nullptr;
    AVIOContext *io = nullptr;
    AVFormatContext *fmt = nullptr;
    AVCodecContext *dec = nullptr;
    AVPacket *pkt = nullptr;
    AVFrame *frame = nullptr;
    int index = -1;
    Kind kind = Kind::Video;
    AVRational timeBase{1, 1000};
    int64_t startPts = AV_NOPTS_VALUE;
    bool flushed = false;   // end of file reached and the decoder drained
};

namespace {

int readPacket(void *opaque, uint8_t *buf, int size) {
    Stream *s = static_cast<Stream *>(opaque);
    const size_t got = fread(buf, 1, (size_t)size, s->file);
    if (got == 0) return AVERROR_EOF;
    return (int)got;
}

int64_t seekFile(void *opaque, int64_t offset, int whence) {
    Stream *s = static_cast<Stream *>(opaque);
    if (whence == AVSEEK_SIZE) {
        const long here = ftell(s->file);
        if (fseek(s->file, 0, SEEK_END) != 0) return -1;
        const long size = ftell(s->file);
        fseek(s->file, here, SEEK_SET);
        return size;
    }
    whence &= ~AVSEEK_FORCE;
    if (fseek(s->file, (long)offset, whence) != 0) return -1;
    return ftell(s->file);
}

int64_t toMs(const Stream *s, int64_t pts) {
    if (pts == AV_NOPTS_VALUE) return 0;
    const int64_t base = s->startPts == AV_NOPTS_VALUE ? 0 : s->startPts;
    const int64_t ms = av_rescale_q(pts - base, s->timeBase, AVRational{1, 1000});
    return ms < 0 ? 0 : ms;
}

// One decoded frame into s->frame: 1, 0 at the end, -1 on error.
int decodeNext(Stream *s) {
    for (;;) {
        int rc = avcodec_receive_frame(s->dec, s->frame);
        if (rc == 0) return 1;
        if (rc == AVERROR_EOF) { s->flushed = true; return 0; }
        if (rc != AVERROR(EAGAIN)) return -1;
        if (s->flushed) return 0;
        rc = av_read_frame(s->fmt, s->pkt);
        if (rc < 0) {
            // End of file (or a read error): drain what the decoder holds.
            avcodec_send_packet(s->dec, nullptr);
            continue;
        }
        if (s->pkt->stream_index == s->index) {
            rc = avcodec_send_packet(s->dec, s->pkt);
            // A broken packet is skipped, as browsers do.
            (void)rc;
        }
        av_packet_unref(s->pkt);
    }
}

// Copies `n` bytes of a row and repeats the last byte up to `total`.
inline void copyRow(uint8_t *dst, const uint8_t *src, int n, int total) {
    memcpy(dst, src, (size_t)n);
    if (total > n) memset(dst + n, src[n - 1], (size_t)(total - n));
}

inline void interleaveRow(uint8_t *dst, const uint8_t *u, const uint8_t *v, int n, int total) {
    int x = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    for (; x + 16 <= n; x += 16) {
        uint8x16x2_t uv;
        uv.val[0] = vld1q_u8(u + x);
        uv.val[1] = vld1q_u8(v + x);
        vst2q_u8(dst + 2 * x, uv);
    }
#endif
    for (; x < n; ++x) {
        dst[2 * x] = u[x];
        dst[2 * x + 1] = v[x];
    }
    for (; x < total; ++x) {
        dst[2 * x] = u[n - 1];
        dst[2 * x + 1] = v[n - 1];
    }
}

inline int16_t toS16(float f) {
    const float v = f * 32768.0f;
    if (v >= 32767.0f) return 32767;
    if (v <= -32768.0f) return -32768;
    return (int16_t)v;
}

} // namespace

Stream *open(const std::string &path, Kind kind, Info &info, std::string &why, int threads) {
    Stream *s = new Stream();
    s->kind = kind;
    auto fail = [&](const char *what) -> Stream * {
        why = what;
        close(s);
        return nullptr;
    };
    s->file = fopen(path.c_str(), "rb");
    if (!s->file) return fail("cannot open the file");
    const int ioSize = 64 * 1024;
    uint8_t *ioBuf = static_cast<uint8_t *>(av_malloc(ioSize));
    if (!ioBuf) return fail("out of memory");
    s->io = avio_alloc_context(ioBuf, ioSize, 0, s, readPacket, nullptr, seekFile);
    if (!s->io) { av_free(ioBuf); return fail("out of memory"); }
    s->fmt = avformat_alloc_context();
    if (!s->fmt) return fail("out of memory");
    s->fmt->pb = s->io;
    s->fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
    if (avformat_open_input(&s->fmt, nullptr, nullptr, nullptr) < 0) {
        s->fmt = nullptr;   // freed by avformat_open_input on failure
        return fail("not a WebM file");
    }
    if (avformat_find_stream_info(s->fmt, nullptr) < 0) return fail("no stream info");
    const AVMediaType want = kind == Kind::Video ? AVMEDIA_TYPE_VIDEO : AVMEDIA_TYPE_AUDIO;
    const AVCodec *codec = nullptr;
    s->index = av_find_best_stream(s->fmt, want, -1, -1, &codec, 0);
    if (s->index < 0 || !codec)
        return fail(kind == Kind::Video ? "no decodable video stream" : "no decodable sound stream");
    AVStream *st = s->fmt->streams[s->index];
    // Only our stream's packets are wanted; the demuxer still reads past the
    // others, but skips their payload.
    for (unsigned i = 0; i < s->fmt->nb_streams; ++i)
        if ((int)i != s->index) s->fmt->streams[i]->discard = AVDISCARD_ALL;
    s->dec = avcodec_alloc_context3(codec);
    if (!s->dec) return fail("out of memory");
    if (avcodec_parameters_to_context(s->dec, st->codecpar) < 0) return fail("bad codec parameters");
    s->dec->thread_count = kind == Kind::Video && threads > 1 ? threads : 1;
    s->dec->thread_type = FF_THREAD_FRAME;
    if (avcodec_open2(s->dec, codec, nullptr) < 0) return fail("decoder did not open");
    s->pkt = av_packet_alloc();
    s->frame = av_frame_alloc();
    if (!s->pkt || !s->frame) return fail("out of memory");
    s->timeBase = st->time_base;
    s->startPts = st->start_time;
    info = Info{};
    info.codec = codec->name;
    if (kind == Kind::Video) {
        info.width = st->codecpar->width;
        info.height = st->codecpar->height;
        if (info.width <= 0 || info.height <= 0) return fail("no picture size");
    } else {
        info.rate = st->codecpar->sample_rate;
        info.channels = std::min(2, st->codecpar->ch_layout.nb_channels);
        if (info.rate <= 0 || info.channels <= 0) return fail("no sound format");
    }
    if (st->duration != AV_NOPTS_VALUE)
        info.durationMs = (uint64_t)av_rescale_q(st->duration, st->time_base, AVRational{1, 1000});
    else if (s->fmt->duration != AV_NOPTS_VALUE)
        info.durationMs = (uint64_t)(s->fmt->duration / 1000);
    return s;
}

int nextVideo(Stream *s, uint8_t *dst, int dstW, int dstH, int64_t &ptsMs) {
    if (!s || s->kind != Kind::Video) return -1;
    const int rc = decodeNext(s);
    if (rc <= 0) return rc;
    AVFrame *f = s->frame;
    if ((f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVA420P) ||
        f->width <= 0 || f->height <= 0) {
        av_frame_unref(f);
        return -1;
    }
    const int w = std::min(f->width, dstW), h = std::min(f->height, dstH);
    for (int y = 0; y < dstH; ++y)
        copyRow(dst + (size_t)y * dstW, f->data[0] + (size_t)std::min(y, h - 1) * f->linesize[0], w, dstW);
    uint8_t *uv = dst + (size_t)dstW * dstH;
    const int cw = (w + 1) / 2, ch = (h + 1) / 2;
    for (int y = 0; y < dstH / 2; ++y) {
        const int sy = std::min(y, ch - 1);
        interleaveRow(uv + (size_t)y * dstW, f->data[1] + (size_t)sy * f->linesize[1],
                      f->data[2] + (size_t)sy * f->linesize[2], cw, dstW / 2);
    }
    ptsMs = toMs(s, f->best_effort_timestamp);
    av_frame_unref(f);
    return 1;
}

int nextAudio(Stream *s, std::vector<int16_t> &pcm, int &rate, int &channels, int64_t &ptsMs) {
    if (!s || s->kind != Kind::Audio) return -1;
    const int rc = decodeNext(s);
    if (rc <= 0) return rc;
    AVFrame *f = s->frame;
    const int inCh = f->ch_layout.nb_channels;
    const int n = f->nb_samples;
    if (inCh <= 0 || n < 0) { av_frame_unref(f); return -1; }
    const int outCh = std::min(2, inCh);
    pcm.resize((size_t)n * outCh);
    switch (f->format) {
        case AV_SAMPLE_FMT_FLTP:
            for (int c = 0; c < outCh; ++c) {
                const float *src = reinterpret_cast<const float *>(f->extended_data[c]);
                for (int i = 0; i < n; ++i) pcm[(size_t)i * outCh + c] = toS16(src[i]);
            }
            break;
        case AV_SAMPLE_FMT_FLT: {
            const float *src = reinterpret_cast<const float *>(f->data[0]);
            for (int i = 0; i < n; ++i)
                for (int c = 0; c < outCh; ++c) pcm[(size_t)i * outCh + c] = toS16(src[(size_t)i * inCh + c]);
            break;
        }
        case AV_SAMPLE_FMT_S16P:
            for (int c = 0; c < outCh; ++c) {
                const int16_t *src = reinterpret_cast<const int16_t *>(f->extended_data[c]);
                for (int i = 0; i < n; ++i) pcm[(size_t)i * outCh + c] = src[i];
            }
            break;
        case AV_SAMPLE_FMT_S16: {
            const int16_t *src = reinterpret_cast<const int16_t *>(f->data[0]);
            for (int i = 0; i < n; ++i)
                for (int c = 0; c < outCh; ++c) pcm[(size_t)i * outCh + c] = src[(size_t)i * inCh + c];
            break;
        }
        default:
            av_frame_unref(f);
            return -1;
    }
    rate = f->sample_rate;
    channels = outCh;
    ptsMs = toMs(s, f->best_effort_timestamp);
    av_frame_unref(f);
    return 1;
}

void setFastDecode(Stream *s, bool fast) {
    if (s && s->dec) s->dec->skip_loop_filter = fast ? AVDISCARD_ALL : AVDISCARD_DEFAULT;
}

bool rewind(Stream *s) {
    if (!s || !s->fmt) return false;
    if (av_seek_frame(s->fmt, s->index, s->startPts == AV_NOPTS_VALUE ? 0 : s->startPts,
                      AVSEEK_FLAG_BACKWARD) < 0)
        return false;
    avcodec_flush_buffers(s->dec);
    s->flushed = false;
    return true;
}

void close(Stream *s) {
    if (!s) return;
    av_frame_free(&s->frame);
    av_packet_free(&s->pkt);
    avcodec_free_context(&s->dec);
    if (s->fmt) avformat_close_input(&s->fmt);
    if (s->io) {
        av_freep(&s->io->buffer);
        avio_context_free(&s->io);
    }
    if (s->file) fclose(s->file);
    delete s;
}

} // namespace webm_movie
