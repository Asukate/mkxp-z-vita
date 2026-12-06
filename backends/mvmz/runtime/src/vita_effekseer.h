#pragma once

#include <cstdint>

namespace dom { struct Canvas; }

namespace vita_effekseer {

bool init();
void shutdown();
bool isAvailable();

// Load an .efkefc effect relative to the game root (e.g. "effects/Slash.efkefc").
// Returns an opaque effect id (> 0) on success, or 0 on failure.
int loadEffect(const char *url, float magnification = 1.0f);
void releaseEffect(int effectId);

// Playback handle management.
int play(int effectId);
void stop(int handleId);
void stopAll();
bool exists(int handleId);
void setLocation(int handleId, float x, float y, float z);
void setRotation(int handleId, float x, float y, float z);
void setScale(int handleId, float x, float y, float z);
void setSpeed(int handleId, float speed);

// Advance simulation by deltaFrames (60 fps units, default 1.0f).
void update(float deltaFrames = 1.0f);

// Camera / projection matrices (16 floats, column-major WebGL/Effekseer layout).
void setProjectionMatrix(const float *m16);
void setCameraMatrix(const float *m16);

// Render a single active handle directly into the target Canvas's GPU FBO at
// canvas-space viewport (vx, vy, vw, vh).
void drawHandle(dom::Canvas *target, int handleId, int vx, int vy, int vw, int vh);

} // namespace vita_effekseer
