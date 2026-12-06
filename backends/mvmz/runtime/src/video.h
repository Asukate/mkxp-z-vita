#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vita_video {

// Native HTML-video backend for the PS Vita runtime.
//
// RPG Maker MV uses an HTML <video> element for event command 261. On Vita we
// map that element to SceAvPlayer so H.264/AAC MP4 playback uses the hardware
// decoder. The game update loop can pause while State::Playing; SceAvPlayer
// keeps A/V timing independently.
enum class State {
    Idle,
    Loading,
    Ready,
    Playing,
    Paused,
    Ended,
    Error,
};

struct Status {
    State state = State::Idle;
    int width = 0;
    int height = 0;
    uint64_t durationMs = 0;
    uint64_t currentTimeMs = 0;
    int audioChannels = 0;
    int audioSampleRate = 0;
    bool loop = false;
    uint64_t decodedFrames = 0;
    uint64_t frameGeneration = 0;
    int lastError = 0;
};

bool init();
void shutdown();

bool load(const std::string &path, bool loop);
bool play();
bool pause();
void stop();
void setLooping(bool loop);
void setVolume(float volume);

// Poll stream/video state and acquire the newest decoded YUV frame.
void pump();

// The WebAudio mixer thread owns the already-hardware-verified BGM output port.
// It calls this while a movie is playing to drain SceAvPlayer's decoded AAC
// PCM without opening a competing Vita audio port. The copied PCM is signed
// 16-bit interleaved samples.
bool copyAudioFrame(std::vector<int16_t> &pcm, int &sampleRate, int &channels);

Status status();
bool isPlaying();
// True while an RPG Maker video command must keep the game update suspended,
// including paused/loading states.
bool isBlocking();
bool isPresenting();
bool hasFrame();

// GL texture whose SceGxmTexture backing points directly at the latest
// SceAvPlayer YUV frame. Valid only when hasFrame() is true.
uint32_t textureId();
int frameWidth();
int frameHeight();
uint64_t frameGeneration();

} // namespace vita_video
