#pragma once
enum SceAudioOutChannelFlag { SCE_AUDIO_VOLUME_FLAG_L_CH = 1, SCE_AUDIO_VOLUME_FLAG_R_CH = 2 };
enum { SCE_AUDIO_OUT_PORT_TYPE_BGM = 1, SCE_AUDIO_OUT_MODE_STEREO = 1,
       SCE_AUDIO_OUT_MODE_MONO = 0, SCE_AUDIO_OUT_MAX_VOL = 32768,
       SCE_AUDIO_ALC_OFF = 0, SCE_AUDIO_MIN_LEN = 64, SCE_AUDIO_MAX_LEN = 65472 };
using SceAudioOutMode = int;
using SceSize = unsigned int;
inline int sceAudioOutSetConfig(int, SceSize, int, SceAudioOutMode) { return 0; }
inline int sceAudioOutOpenPort(int, int, int, int) { return -1; }
inline int sceAudioOutSetVolume(int, SceAudioOutChannelFlag, const int*) { return 0; }
inline int sceAudioOutSetAlcMode(int) { return 0; }
inline int sceAudioOutGetAdopt(int) { return 1; }
inline int sceAudioOutReleasePort(int) { return 0; }
inline int sceAudioOutOutput(int, const void*) { return 0; }
inline int sceAudioOutGetRestSample(int) { return 0; }
