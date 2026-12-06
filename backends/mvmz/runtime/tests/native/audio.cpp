// Compile the production implementation with only the Vita output API stubbed.
// Including the TU exposes the mixer callback for deterministic sample checks.
#include "../../src/audio.cpp"
#include "../../src/jsbridge.cpp"
#include <cassert>
#include <fstream>
#include <iterator>
#include <filesystem>
#include <thread>
namespace host { namespace hostimpl { void setGameRoot(const std::string &); } }

namespace vita_video {
bool copyAudioFrame(std::vector<int16_t>&, int&, int&) { return false; }
bool isPlaying() { return false; }
}

static std::vector<uint8_t> read(const char *path) {
    std::ifstream f(path, std::ios::binary);
    assert(f);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

int main(int argc, char **argv) {
    assert(argc == 2 || argc == 3);
    auto ogg = read(argv[1]);
    JSRuntime *rt = JS_NewRuntime();
    JSContext *ctx = JS_NewContext(rt);
    JSValue chunks = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, chunks, 0, JS_NewArrayBufferCopy(ctx, ogg.data(), ogg.size()));
    JSValue result = jsbridge::js_native_vorbis_decode(ctx, JS_UNDEFINED, 1, &chunks);
    JSValue error = JS_GetPropertyStr(ctx, result, "error");
    const char *s = JS_ToCString(ctx, error);
    printf("native Vorbis error=%s\n", s ? s : "<none>");
    if (s) JS_FreeCString(ctx, s);
    assert(JS_IsUndefined(error));
    JSValue data = JS_GetPropertyStr(ctx, result, "data");
    JSValue channel = JS_GetPropertyUint32(ctx, data, 0);
    size_t offset = 0, length = 0, element = 0;
    JSValue backing = JS_GetTypedArrayBuffer(ctx, channel, &offset, &length, &element);
    assert(!JS_IsException(backing) && element == sizeof(float) && length > 1000);
    size_t bytes = 0;
    uint8_t *samples = JS_GetArrayBuffer(ctx, &bytes, backing);
    assert(samples && bytes >= offset + length);
    bool nonzero = false;
    for (size_t i = 0; i < length / sizeof(float); ++i)
        if (((float *)(samples + offset))[i] != 0) nonzero = true;
    assert(nonzero);
    JS_FreeValue(ctx, backing); JS_FreeValue(ctx, channel); JS_FreeValue(ctx, data);
    JS_FreeValue(ctx, error); JS_FreeValue(ctx, result); JS_FreeValue(ctx, chunks);

    jsbridge::installAudioBufferClass(ctx);
    JSContext *second = JS_NewContext(rt);
    assert(second);
    jsbridge::installAudioBufferClass(second);
    int secondId = vita_audio::createEmptyBuffer(2, 17, 44100);
    JSValue secondBuffer = jsbridge::newAudioBuffer(second, secondId);
    JSValue secondMethod = JS_GetPropertyStr(second, secondBuffer, "hasOwnProperty");
    assert(JS_IsFunction(second, secondMethod));
    JS_FreeValue(second, secondMethod);
    JS_FreeValue(second, secondBuffer);
    JS_FreeContext(second);
    assert(vita_audio::diagnostics().pcmBytes == 0);
    // Exercise the real bridge paths without starting a device output thread.
    vita_audio::g_port = 0;
    vita_audio::g_mixerStarted = true;
    JSValue arguments[] = {JS_NewInt32(ctx, 2), JS_NewInt32(ctx, 4410), JS_NewInt32(ctx, 44100)};
    JSValue buffer = jsbridge::js_context_create_buffer(ctx, JS_UNDEFINED, 3, arguments);
    assert(!JS_IsException(buffer));
    JSValue hasOwn = JS_GetPropertyStr(ctx, buffer, "hasOwnProperty");
    assert(JS_IsFunction(ctx, hasOwn));
    JS_FreeValue(ctx, hasOwn);
    assert(vita_audio::diagnostics().pcmBytes == 4410 * 4);
    JSValue source = jsbridge::js_create_buffer_source(ctx, JS_UNDEFINED, 0, nullptr);
    JS_SetPropertyStr(ctx, source, "buffer", JS_DupValue(ctx, buffer));
    JS_SetPropertyStr(ctx, buffer, "__bufferId", JS_NewInt32(ctx, 999));
    assert(jsbridge::audioBufferIdOf(ctx, buffer) != 999);
    JS_FreeValue(ctx, buffer);
    JS_RunGC(rt);
    assert(vita_audio::diagnostics().pcmBytes == 4410 * 4);
    // A cycle must still release native PCM when the source becomes unreachable.
    JS_SetPropertyStr(ctx, source, "self", JS_DupValue(ctx, source));
    JS_FreeValue(ctx, source);
    JS_RunGC(rt);
    assert(vita_audio::diagnostics().pcmBytes == 0);
    JSValue fake = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, fake, "__bufferId", JS_NewInt32(ctx, 1));
    assert(jsbridge::audioBufferIdOf(ctx, fake) == 0);
    JS_FreeValue(ctx, fake);

    // Both Promise and MV callback consumers keep the same native-backed owner.
    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "decode", JS_NewCFunction(ctx, jsbridge::js_decode_audio_data, "decode", 3));
    JS_SetPropertyStr(ctx, global, "bytes", JS_NewArrayBufferCopy(ctx, ogg.data(), ogg.size()));
    const char *script = "globalThis.promise=decode(bytes,b=>globalThis.callbackBuffer=b); promise.then(b=>globalThis.promiseBuffer=b)";
    JSValue evaluated = JS_Eval(ctx, script, strlen(script), "decode", JS_EVAL_TYPE_GLOBAL);
    assert(!JS_IsException(evaluated)); JS_FreeValue(ctx, evaluated);
    JSContext *jobCtx;
    while (JS_IsJobPending(rt)) assert(JS_ExecutePendingJob(rt, &jobCtx) >= 0);
    uint64_t retained = vita_audio::diagnostics().pcmBytes;
    assert(retained > 0);
    JS_SetPropertyStr(ctx, global, "promiseBuffer", JS_UNDEFINED);
    JS_SetPropertyStr(ctx, global, "callbackBuffer", JS_UNDEFINED);
    JS_SetPropertyStr(ctx, global, "promise", JS_UNDEFINED);
    JS_RunGC(rt);
    assert(vita_audio::diagnostics().pcmBytes == 0);
    JS_FreeValue(ctx, global);

    vita_audio::g_voices.resize(vita_audio::kMaxVoices);
    int a = vita_audio::createBuffer(ogg.data(), ogg.size());
    int b = vita_audio::createBuffer(ogg.data(), ogg.size());
    assert(a && b == a);
    uint64_t pcm = vita_audio::diagnostics().pcmBytes;
    assert(pcm > 0);
    int channels = 0, rate = 0;
    short *reference = nullptr;
    const int frames = stb_vorbis_decode_memory(ogg.data(), (int)ogg.size(), &channels, &rate, &reference);
    assert(frames > 0 && reference);
    const uint64_t expectedFrames = ((uint64_t)frames * 44100 + rate - 1) / rate;
    assert(pcm == expectedFrames * 4);
    const auto &actual = vita_audio::g_stores[vita_audio::bufferSlotLocked(a)].samples;
    for (uint64_t i = 0; i < expectedFrames; ++i) {
        const uint64_t source = i * rate;
        const size_t lo = source / 44100;
        const size_t hi = std::min(lo + 1, (size_t)frames - 1);
        const double fraction = (double)(source % 44100) / 44100;
        for (int ch = 0; ch < 2; ++ch) {
            const int inputChannel = channels == 1 ? 0 : ch;
            const short low = reference[lo * channels + inputChannel];
            const short high = reference[hi * channels + inputChannel];
            const short expected = (short)(low + (high - low) * fraction);
            assert(std::abs((int)actual[i * 2 + ch] - expected) <= 1);
        }
    }
    free(reference);
    vita_audio::freeBuffer(a);
    assert(vita_audio::diagnostics().pcmBytes == pcm); // second decode owns it
    int voice = 0;
    vita_audio::playBuffer(b, false, 1, &voice);
    assert(voice && vita_audio::voiceIsPlaying(voice));
    vita_audio::pauseVoice(voice);
    vita_audio::freeBuffer(b);
    assert(vita_audio::diagnostics().pcmBytes == pcm); // paused voice owns it
    vita_audio::resumeVoice(voice);
    int16_t mixed[2048];
    vita_audio::mixCallback(mixed, 1024);
    bool audible = false;
    for (auto x : mixed) if (x) audible = true;
    assert(audible);
    vita_audio::stopVoice(voice);
    assert(vita_audio::diagnostics().pcmBytes == 0);
    int replay = vita_audio::createBuffer(ogg.data(), ogg.size());
    vita_audio::playBuffer(replay, false, 1, &voice);
    for (uint64_t i = 0; i < expectedFrames / 1024 + 2; ++i)
        vita_audio::mixCallback(mixed, 1024);
    assert(!vita_audio::voiceIsPlaying(voice));
    assert(vita_audio::diagnostics().pcmBytes == pcm); // live buffer survives EOF
    vita_audio::playBuffer(replay, false, 1, &voice);
    vita_audio::freeBuffer(replay);
    for (uint64_t i = 0; i < expectedFrames / 1024 + 2; ++i)
        vita_audio::mixCallback(mixed, 1024);
    assert(vita_audio::diagnostics().pcmBytes == 0); // EOF releases last voice
    int full = vita_audio::createEmptyBuffer(2, 12 * 1024 * 1024, 44100);
    assert(full && vita_audio::diagnostics().pcmBytes == 48ull * 1024 * 1024);
    assert(vita_audio::createEmptyBuffer(2, 1, 44100) == 0);
    assert(vita_audio::createBuffer(ogg.data(), ogg.size()) == 0);
    assert(vita_audio::bufferLength(full) == 12 * 1024 * 1024);
    vita_audio::freeBuffer(full);
    int fresh = vita_audio::createEmptyBuffer(2, 4410, 44100);
    assert(fresh && fresh != a && vita_audio::bufferLength(a) == 0);
    vita_audio::freeBuffer(fresh);
    assert(vita_audio::createEmptyBuffer(2, 13 * 1024 * 1024, 44100) == 0);
    assert(vita_audio::diagnostics().pcmBytes == 0);
    for (int i = 0; i < 100; ++i) {
        int id = vita_audio::createBuffer(ogg.data(), ogg.size());
        assert(id);
        vita_audio::freeBuffer(id);
        assert(vita_audio::diagnostics().pcmBytes == 0);
    }
    // Exercise MZ decryption with a synthetic per-game key and isolated cache.
    const auto previousCwd = std::filesystem::current_path();
    const auto fixture = std::filesystem::path(argv[1]).parent_path() / "encrypted-stream";
    std::filesystem::create_directories(fixture / "data");
    std::filesystem::current_path(fixture);
    host::hostimpl::setGameRoot(fixture.string());
    const char *systemJson = "{\"encryptionKey\":\"000102030405060708090a0b0c0d0e0f\"}";
    assert(host::writeFile("data/System.json", (const uint8_t *)systemJson, strlen(systemJson)));
    std::vector<uint8_t> encrypted = {0x52,0x50,0x47,0x4d,0x56,0,0,0,0,3,1,0,0,0,0,0};
    encrypted.insert(encrypted.end(), ogg.begin(), ogg.end());
    for (int i = 0; i < 16; ++i) encrypted[16 + i] ^= i;
    assert(host::writeFile("track.ogg_", encrypted.data(), encrypted.size()));
    std::string prepared;
    assert(host::prepareVorbisStreamFile("track.ogg_", &prepared));
    assert(read(prepared.c_str()) == ogg);
    assert(host::removeFile("data/System.json"));
    assert(!host::prepareVorbisStreamFile("track.ogg_", &prepared));
    std::filesystem::current_path(previousCwd);
    host::hostimpl::setGameRoot("");

    // File-backed streams retain their identities across slot reuse and reject
    // capacity exhaustion without evicting another owner's paused decoder.
    vita_audio::StreamInfo info;
    int stream = vita_audio::createStream(argv[1], &info);
    assert(stream && info.duration > 0 && info.totalFrames > 0);
    vita_audio::playStream(stream, false, 1.0f, 0);
    vita_audio::mixCallback(mixed, 1024);
    audible = false;
    for (auto x : mixed) if (x) audible = true;
    assert(audible && vita_audio::streamPosition(stream) > 0);
    vita_audio::closeStream(stream);
    int replacement = vita_audio::createStream(argv[1], nullptr);
    assert(replacement && replacement != stream);
    vita_audio::closeStream(stream);
    assert(vita_audio::streamDuration(replacement) > 0);
    vita_audio::closeStream(replacement);
    std::vector<int> streams;
    for (int i = 0; i < 23; ++i) {
        int id = vita_audio::createStream(argv[1], nullptr);
        assert(id); streams.push_back(id);
    }
    assert(vita_audio::createStream(argv[1], nullptr) == 0);
    for (int id : streams) {
        assert(vita_audio::streamDuration(id) > 0);
        vita_audio::closeStream(id);
    }
    JSValue elementAudio = jsbridge::js_audio_element_new(ctx, JS_UNDEFINED, 0, nullptr);
    JS_SetPropertyStr(ctx, elementAudio, "src", JS_NewString(ctx, argv[1]));
    jsbridge::js_audio_element_load(ctx, elementAudio, 0, nullptr);
    stream = jsbridge::audioElementStreamId(ctx, elementAudio);
    assert(stream && vita_audio::streamDuration(stream) > 0);
    JS_SetPropertyStr(ctx, elementAudio, "__streamId", JS_NewInt32(ctx, replacement));
    assert(jsbridge::audioElementStreamId(ctx, elementAudio) == stream);
    JSValue gain = JS_NewObject(ctx), master = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, gain, "value", JS_NewFloat64(ctx, 0.5));
    JS_SetPropertyStr(ctx, master, "value", JS_NewFloat64(ctx, 0.4));
    JS_SetPropertyStr(ctx, elementAudio, "__nativeGain", gain);
    JS_SetPropertyStr(ctx, elementAudio, "__nativeMasterGain", master);
    assert(std::abs(jsbridge::audioElementVolume(ctx, elementAudio) - 0.2) < 1e-9);
    JS_SetPropertyStr(ctx, elementAudio, "self", JS_DupValue(ctx, elementAudio));
    JS_FreeValue(ctx, elementAudio); JS_RunGC(rt);
    assert(vita_audio::streamDuration(stream) == 0);
    elementAudio = jsbridge::js_audio_element_new(ctx, JS_UNDEFINED, 0, nullptr);
    JS_SetPropertyStr(ctx, elementAudio, "src", JS_NewString(ctx, argv[1]));
    jsbridge::js_audio_element_play(ctx, elementAudio, 0, nullptr);
    stream = jsbridge::audioElementStreamId(ctx, elementAudio);
    assert(stream && jsbridge::g_activeAudioElements.size() == 1);
    JS_FreeValue(ctx, elementAudio); JS_RunGC(rt);
    assert(vita_audio::streamDuration(stream) > 0); // active playback retains wrapper
    for (uint64_t i = 0; i < expectedFrames / 1024 + 2; ++i)
        vita_audio::mixCallback(mixed, 1024);
    jsbridge::pumpNativeAudioElements(ctx);
    JS_RunGC(rt);
    assert(jsbridge::g_activeAudioElements.empty());
    assert(vita_audio::streamDuration(stream) == 0);
    second = JS_NewContext(rt);
    elementAudio = jsbridge::js_audio_element_new(second, JS_UNDEFINED, 0, nullptr);
    hasOwn = JS_GetPropertyStr(second, elementAudio, "hasOwnProperty");
    assert(JS_IsFunction(second, hasOwn));
    JS_FreeValue(second, hasOwn); JS_FreeValue(second, elementAudio); JS_FreeContext(second);
    assert(vita_audio::diagnostics().pcmBytes == 0);
    // The mixer runs concurrently with scene-side decode, wrapper collection,
    // stream replacement, and seeks. Exercise the actual production locks.
    std::atomic<bool> mixing{true};
    std::thread worker([&]() {
        int16_t output[2048];
        while (mixing.load()) {
            vita_audio::mixCallback(output, 1024);
            std::this_thread::yield();
        }
    });
    for (int i = 0; i < 300; ++i) {
        int id = vita_audio::createBuffer(ogg.data(), ogg.size());
        assert(id);
        int currentVoice = 0;
        vita_audio::playBuffer(id, true, 0.5f, &currentVoice);
        vita_audio::freeBuffer(id);
        int currentStream = vita_audio::createStream(argv[1], nullptr);
        assert(currentStream);
        vita_audio::playStream(currentStream, true, 0.5f, 0.01);
        vita_audio::pauseStream(currentStream);
        vita_audio::resumeStream(currentStream);
        vita_audio::stopVoice(currentVoice);
        vita_audio::closeStream(currentStream);
        JS_RunGC(rt);
    }
    mixing.store(false); worker.join();
    assert(vita_audio::diagnostics().pcmBytes == 0);
    puts("concurrent decode/mix/control/collection PASS");
    if (argc == 3) {
        int longStream = vita_audio::createStream(argv[2], &info);
        assert(longStream && info.duration > 500);
        vita_audio::playStream(longStream, false, 1, 0);
        audible = false;
        const size_t grains = (size_t)std::ceil(info.duration * 44100 / 1024) + 2;
        for (size_t i = 0; i < grains; ++i) {
            vita_audio::mixCallback(mixed, 1024);
            for (auto x : mixed) if (x) audible = true;
            const auto &st = vita_audio::g_streams[vita_audio::streamSlotLocked(longStream)];
            assert(st.queue.capacity() <= vita_audio::kStreamQueueFrames * 2);
            assert(vita_audio::diagnostics().pcmBytes == 0);
        }
        assert(audible && !vita_audio::streamIsPlaying(longStream));
        assert(std::abs(vita_audio::streamPosition(longStream) - info.duration) < 0.1);
        vita_audio::playStream(longStream, true, 1, info.duration - 0.1);
        for (int i = 0; i < 20; ++i) vita_audio::mixCallback(mixed, 1024);
        assert(vita_audio::streamIsPlaying(longStream));
        vita_audio::closeStream(longStream);
        puts("full-length streaming/EOF/loop/bounded-queue PASS");
    }
    JS_FreeContext(ctx); JS_FreeRuntime(rt);
    puts("native audio PASS");
}
