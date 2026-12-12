#include "wmv-player.h"
#include "wmv-decoder.h"
#include "alstream.h"
#include "debugwriter.h"
#include "exception.h"
#include "filesystem.h"
#include "graphics.h"
#include "input.h"
#include "sharedstate.h"
#include <SDL_timer.h>
#include <algorithm>

namespace hardrpg {
namespace {
struct Player : WmvSink, FileSystem::OpenHandler {
    Graphics &graphics = shState->graphics();
    SDL_RWops file{};
    const PresentWmv &present;
    bool skippable, started = false;
    Uint32 start = 0, lastInput = 0;
    float gain;
    static constexpr int capacity = 48;
    ALuint source = 0, buffers[capacity]{}, idle[capacity]{};
    int available = 0, queued = 0;

    Player(int volume, bool skip, const PresentWmv &draw)
        : present(draw), skippable(skip), gain(std::max(0, std::min(volume, 100)) / 100.0f) {}

    ~Player()
    {
        if (source) {
            alSourceStop(source);
            alSourcei(source, AL_BUFFER, 0);
            alDeleteSources(1, &source);
            if (buffers[0]) alDeleteBuffers(capacity, buffers);
        }
        if (file.close) SDL_RWclose(&file);
    }

    bool tryRead(SDL_RWops &ops, const char *) override
    {
        file = ops;
        return true;
    }
    int read(uint8_t *dst, int bytes) override { return SDL_RWread(&file, dst, 1, bytes); }
    int elapsedMs() override { return started ? int(SDL_GetTicks() - start) : 0; }
    void wait(int ms) override { SDL_Delay(ms); }

    bool cancelled() override
    {
        if (graphics.updateMovieInput(nullptr)) return true;
        Uint32 now = SDL_GetTicks();
        if (!skippable || now - lastInput < 12) return false;
        lastInput = now;
        shState->input().update();
        return shState->input().isTriggered(Input::B) || shState->input().isTriggered(Input::C);
    }

    void resumeSound()
    {
        if (!source || !started || available == capacity) return;
        ALint state = 0;
        alGetSourcei(source, AL_SOURCE_STATE, &state);
        if (state != AL_PLAYING) alSourcePlay(source);
    }

    void sound(const int16_t *stereo, int frames) override
    {
        if (!gain) return;
        if (!source) {
            alGetError();
            alGenSources(1, &source);
            if (!source) { gain = 0; return; }
            alGenBuffers(capacity, buffers);
            if (alGetError() != AL_NO_ERROR) { gain = 0; return; }
            alSourcef(source, AL_GAIN, gain);
            std::copy(buffers, buffers + capacity, idle);
            available = capacity;
        }
        ALint processed = 0;
        alGetSourcei(source, AL_BUFFERS_PROCESSED, &processed);
        while (processed-- > 0 && available < capacity)
            alSourceUnqueueBuffers(source, 1, &idle[available++]);
        if (!available) return;
        ALuint buffer = idle[--available];
        alBufferData(buffer, AL_FORMAT_STEREO16, stereo, frames * 4, 48000);
        alSourceQueueBuffers(source, 1, &buffer);
        if (alGetError() != AL_NO_ERROR) { gain = 0; return; }
        queued += frames;
        resumeSound();
    }

    void picture(uint8_t *rgba, int w, int h) override
    {
        // The first present may compile shaders. Start audio and its clock
        // only after the picture has made it through that cold path.
        present(rgba, w, h);
        if (!started) {
            start = SDL_GetTicks();
            started = true;
            resumeSound();
        }
    }

    void drain()
    {
        if (!source || !started) return;
        Uint32 since = SDL_GetTicks();
        while (SDL_GetTicks() - since < 750 && !cancelled()) {
            ALint state = 0;
            alGetSourcei(source, AL_SOURCE_STATE, &state);
            if (state != AL_PLAYING) break;
            wait(5);
        }
    }
};
}

void showWmv(const char *filename, int volume, bool skippable, const PresentWmv &present)
{
    Player player(volume, skippable, present);
    try {
        shState->fileSystem().openRead(player, filename);
    } catch (const Exception &e) {
        if (e.type != Exception::NoFileError) throw;
        Debug() << "WMV: missing movie" << filename;
        return;
    }
    Debug() << "WMV: opening" << filename;
    WmvResult result = playWmv(player);
    if (!result.skipped && !result.error) player.drain();
    Debug() << "WMV:" << (result.error ? result.error : result.skipped ? "skipped" : "finished")
            << "pictures" << result.pictures << "dropped" << result.dropped
            << "decoded stereo frames" << result.samples << "queued" << player.queued
            << "ms" << player.elapsedMs();
}
}
