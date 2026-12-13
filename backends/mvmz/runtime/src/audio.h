// audio.h - ogg/vorbis playback for the QuickJS MV runtime.
//
// Design notes:
//  * Output goes to the BGM SceAudioOut port. The MAIN port distorts on real
//    hardware (verified with pure tones across every config), so BGM is the
//    only port that produces clean audio.
//  * Decoding is stb_vorbis (already vendored under third_party/stb), done once
//    per live unique asset; a voice is a cursor over decoded PCM.
//  * A single mixer thread owns the output port and blocks in
//    sceAudioOutOutput, which paces it. Voices are mixed with per-voice volume
//    and optional looping; everything is guarded by one mutex because the JS
//    thread creates/controls voices while the mixer reads them.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>
#include <string>

namespace host { struct VorbisOpen; }
namespace vita_audio {

// Opens the output port and starts the mixer thread. Safe to call twice.
bool init();

// Pause/resume all audio output (freezes playback cursors while HardRPG menu
// or Vita OSK is open) and live master gain (1.0..4.0 from audioBoost setting).
void setPaused(bool paused);
void setMasterGain(float gain);

// Decodes ogg/vorbis bytes into a new voice. Returns a voice id (>= 1) or 0 on
// failure. The PCM is owned by the engine and freed with freeVoice().
int createVoice(const uint8_t *data, size_t size);

// Fast lock-checked lookup: returns an already-decoded buffer handle (bumping
// its owner count) if compressed bytes match a live/cached store, or 0.
int findCachedBuffer(const uint8_t *data, size_t size);

// Decodes into a shared, reference-counted buffer that can be played by several
// buffer sources at once (Web Audio semantics: decodeAudioData returns a buffer
// that sources read from).
// Each successful call acquires one owner, including a deduplicated decode.
// Release it with freeBuffer; playing and paused voices retain PCM separately.
int createBuffer(const uint8_t *data, size_t size);

// File-backed Vorbis path for BGM/BGS/ME and streamed SE. Unlike createBuffer,
// this never materializes the compressed file or decoded track in RAM.
struct StreamInfo {
    int sampleRate = 0;
    int channels = 0;
    uint64_t totalFrames = 0;
    double duration = 0.0;
    uint64_t loopStartFrame = 0;
    uint64_t loopLengthFrames = 0;
};
void prepareStream(host::VorbisOpen &job);
int finishStream(host::VorbisOpen &job, const std::string &path, StreamInfo *outInfo);
int createStream(const std::string &path, StreamInfo *outInfo = nullptr);
// Same as createStream, but plays already-decrypted Ogg bytes from memory.
int createMemoryStream(std::vector<uint8_t> &&bytes, const std::string &label,
                       StreamInfo *outInfo = nullptr);
void closeStream(int stream);
void playStream(int stream, bool loop, float volume, double offsetSeconds);
void pauseStream(int stream);
void resumeStream(int stream);
void stopStream(int stream);
void setStreamVolume(int stream, float volume);
void setStreamLoop(int stream, bool loop);
void setStreamRate(int stream, float rate);
bool streamIsPlaying(int stream);
double streamPosition(int stream);
double streamDuration(int stream);

// Streaming path: a buffer created empty by the game (createBuffer), then filled
// per channel by copyToChannel().
int createEmptyBuffer(int channels, int length, int sampleRate);
void setChannelFloat(int id, int channel, const float *data, int count);
int bufferChannels(int id);
int bufferLength(int id);
int bufferSampleRate(int id);

void freeVoice(int voice);
float bufferDuration(int buffer); // seconds
// Releases one buffer owner. Does not stop any voice using its samples.
void freeBuffer(int buffer);

// Playback control. volume is 0..1; loop restarts at the end.
void playVoice(int voice, bool loop, float volume);
void playBuffer(int buffer, bool loop, float volume, int *outVoice);
void pauseVoice(int voice);
void resumeVoice(int voice);
void stopVoice(int voice);
void setVoiceVolume(int voice, float volume);
void setVoiceLoop(int voice, bool loop);
bool voiceIsPlaying(int voice);
float voicePosition(int voice); // seconds
float voiceDuration(int voice); // seconds

struct Diagnostics {
    unsigned long mixCount = 0;
    unsigned long peakUs = 0;
    unsigned long mixPeakUs = 0;
    unsigned long winMixPeakUs = 0;
    unsigned long streamUnderruns = 0;
    unsigned long outputErrors = 0;
    unsigned int activeVoices = 0;
    unsigned int activeStreams = 0;
    uint64_t pcmBytes = 0;
    int lastPeakSample = 0;
    int lastOutputResult = 0;
    int restSamples = -1;
    int bgmAdopt = -1;
};

// Mixer/output diagnostics. pcmBytes is decoded PCM retained by AudioBuffers.
Diagnostics diagnostics();

// Backward-compatible lightweight counters.
void stats(unsigned long *mixCount, unsigned long *peakUs);

// Non-blocking (try_lock) eviction of unreferenced cached SE PCM buffers
// under memory pressure. Safe to call from allocation-failure reclaim hooks.
size_t trimIdlePcm(size_t targetBytes);

} // namespace vita_audio
