#include "wmv-decoder.h"
#include "wmv-yuv.h"

#include <algorithm>
#include <deque>
#include <memory>
#include <new>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/common.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
}

namespace hardrpg {
namespace {
int readBytes(void *opaque, uint8_t *dst, int size)
{
    int n = static_cast<WmvSink *>(opaque)->read(dst, size);
    return n > 0 ? n : AVERROR_EOF;
}

struct FreePacket {
    void operator()(AVPacket *pkt) const { av_packet_free(&pkt); }
};
using Packet = std::unique_ptr<AVPacket, FreePacket>;

struct Decoder {
    WmvSink &sink;
    WmvResult result;
    AVFormatContext *format = nullptr;
    AVIOContext *io = nullptr;
    AVCodecContext *video = nullptr, *audio = nullptr;
    AVFrame *frame = av_frame_alloc();
    int width = 0, height = 0;
    SwrContext *resample = nullptr;
    uint8_t *pixels = nullptr;
    int16_t *pcm = nullptr;
    int vi = -1, ai = -1;
    int64_t firstTime = AV_NOPTS_VALUE;
    int nextMs = 0;
    int stepMs = 40, consecutiveDrops = 0;

    explicit Decoder(WmvSink &s) : sink(s) {}
    ~Decoder()
    {
        av_free(pcm);
        av_free(pixels);
        swr_free(&resample);

        av_frame_free(&frame);
        avcodec_free_context(&audio);
        avcodec_free_context(&video);
        avformat_close_input(&format);
        if (io) av_freep(&io->buffer);
        avio_context_free(&io);
    }

    AVCodecContext *openStream(int index)
    {
        if (index < 0) return nullptr;
        AVCodecParameters *par = format->streams[index]->codecpar;
        const AVCodec *codec = avcodec_find_decoder(par->codec_id);
        if (!codec) return nullptr;
        AVCodecContext *ctx = avcodec_alloc_context3(codec);
        if (!ctx) return nullptr;
        ctx->thread_count = 1;
        ctx->max_pixels = 1920 * 1088;
        if (avcodec_parameters_to_context(ctx, par) < 0 ||
            avcodec_open2(ctx, codec, nullptr) < 0)
            avcodec_free_context(&ctx);
        return ctx;
    }

    bool open()
    {
        const AVInputFormat *asf = av_find_input_format("asf");
        if (!frame || !asf) return false;
        auto *buffer = static_cast<uint8_t *>(av_malloc(32768));
        if (!buffer) return false;
        io = avio_alloc_context(buffer, 32768, 0, &sink, readBytes, nullptr, nullptr);
        if (!io) { av_free(buffer); return false; }
        format = avformat_alloc_context();
        if (!format) return false;
        format->pb = io;
        format->flags |= AVFMT_FLAG_CUSTOM_IO;
        // The ASF header carries codec parameters. Avoid a second probing pass.
        if (avformat_open_input(&format, nullptr, asf, nullptr) < 0) return false;
        vi = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        video = openStream(vi);
        if (!video || video->width <= 0 || video->height <= 0 ||
            video->width > 1920 || video->height > 1088) return false;
        AVRational rate = format->streams[vi]->avg_frame_rate;
        if (rate.num > 0 && rate.den > 0)
            stepMs = std::max(1, std::min(1000, int(1000.0 * rate.den / rate.num)));
        ai = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
        audio = openStream(ai);
        return true;
    }

    bool stopped()
    {
        if (sink.cancelled()) result.skipped = true;
        return result.skipped;
    }

    bool render()
    {
        int w = frame->width, h = frame->height;
        if (w != video->width || h != video->height || w < 1 || h < 1 ||
            w > 1920 || h > 1088) return false;
        int64_t stamp = frame->best_effort_timestamp;
        int due = nextMs;
        if (stamp != AV_NOPTS_VALUE) {
            if (firstTime == AV_NOPTS_VALUE) firstTime = stamp;
            int64_t delta = av_rescale_q(av_sat_sub64(stamp, firstTime), format->streams[vi]->time_base,
                                         AVRational{1,1000});
            if (delta >= 0 && delta <= nextMs + 2000) due = int(delta);
        }
        nextMs = due + stepMs;
        int delay = due - sink.elapsedMs();
        // If decoding itself is slower than real time, never hide the rest
        // of the movie trying to catch up with a moving clock.
        if (delay < -60 && result.pictures && consecutiveDrops < 2) {
            ++consecutiveDrops;
            ++result.dropped;
            return true;
        }
        consecutiveDrops = 0;
        if (frame->format != AV_PIX_FMT_YUV420P) {
            result.error = "unsupported pixel format";
            return false;
        }
        if (!pixels) {
            width = w;
            height = h;
            pixels = static_cast<uint8_t *>(av_malloc(w*h*4));
            if (!pixels) { result.error = "picture allocation failed"; return false; }
        }
        if (w != width || h != height) { result.error = "video changed size"; return false; }
        for (int row = 0; row < h; ++row)
            wmvRgba(pixels + row*w*4, frame->data[0] + row*frame->linesize[0],
                    frame->data[1] + (row/2)*frame->linesize[1],
                    frame->data[2] + (row/2)*frame->linesize[2], w);
        while ((delay = due - sink.elapsedMs()) > 0) {
            if (stopped()) return false;
            sink.wait(std::min(delay, 8));
        }
        sink.picture(pixels, w, h);
        ++result.pictures;
        return true;
    }

    bool convertSound(bool flush)
    {
        constexpr int capacity = 16384;
        if (!resample) {
            if (flush) return true;
            AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
            pcm = static_cast<int16_t *>(av_malloc(capacity * 4));
            if (!pcm || swr_alloc_set_opts2(&resample, &stereo, AV_SAMPLE_FMT_S16, 48000,
                    &frame->ch_layout, AVSampleFormat(frame->format), frame->sample_rate,
                    0, nullptr) < 0 || swr_init(resample) < 0) return false;
        }
        uint8_t *dst = reinterpret_cast<uint8_t *>(pcm);
        int count = swr_convert(resample, &dst, capacity,
            flush ? nullptr : const_cast<const uint8_t **>(frame->extended_data),
            flush ? 0 : frame->nb_samples);
        if (count < 0) return false;
        if (count) {
            sink.sound(pcm, count);
            result.samples += count;
        }
        return true;
    }

    bool decode(AVCodecContext *ctx, AVPacket *packet)
    {
        if (avcodec_send_packet(ctx, packet) < 0) return false;
        for (;;) {
            int rc = avcodec_receive_frame(ctx, frame);
            if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) return true;
            if (rc < 0) return false;
            bool ok = ctx == video ? render() : convertSound(false);
            av_frame_unref(frame);
            if (!ok) return false;
        }
    }

    const char *run()
    {
        if (!open()) return "cannot open ASF video";
        // ASF can store over a second of pictures before the first sound packet.
        // Look ahead in compressed packets only, bounded even for a broken stream.
        std::deque<Packet> pictures;
        int bytes = 0;
        bool eof = false;
        while (!eof || !pictures.empty()) {
            if (stopped()) return nullptr;
            if (!eof && (pictures.empty() || (audio && pictures.size() < 150 &&
                bytes < 4*1024*1024 && result.samples / 48 < sink.elapsedMs() + 350))) {
                Packet packet(av_packet_alloc());
                if (!packet) return "packet allocation failed";
                if (av_read_frame(format, packet.get()) < 0) {
                    eof = true;
                    if (audio && decode(audio, nullptr)) convertSound(true);
                } else if (packet->stream_index == vi) {
                    bytes += packet->size;
                    pictures.emplace_back(std::move(packet));
                } else if (audio && packet->stream_index == ai && !decode(audio, packet.get())) {
                    // Unsupported or damaged sound must not strand the title screen.
                    avcodec_free_context(&audio);
                }
                continue;
            }
            if (!decode(video, pictures.front().get()))
                return result.skipped ? nullptr : (result.error ? result.error : "video decode failed");
            bytes -= pictures.front()->size;
            pictures.pop_front();
        }
        if (!decode(video, nullptr) && !result.skipped) return "video flush failed";
        return result.pictures || result.skipped ? nullptr : "no video frames";
    }
};
}

WmvResult playWmv(WmvSink &sink)
{
    Decoder decoder(sink);
    try {
        decoder.result.error = decoder.run();
    } catch (const std::bad_alloc &) {
        decoder.result.error = "movie allocation failed";
    }
    return decoder.result;
}
}
