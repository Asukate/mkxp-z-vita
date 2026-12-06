#pragma once

#include <vitaGL.h>

namespace vita_shader_binary {

// Load a raw psp2cgc GXP program through vitaGL's binary shader API.
// The loader adds vitaGL's serialized-shader header in memory; the GXP files
// committed under shaders/bin remain standard raw SceGxmProgram binaries.
GLuint load(GLenum shaderType, const char *path);

} // namespace vita_shader_binary
