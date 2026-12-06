// Standalone vitaGL contract probe. No game scripts, assets, or saves are used.
#include <vitaGL.h>
#include "vita_shader_binary.h"
#include <psp2/kernel/threadmgr.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" void vita_log(const char *message) {
    static unsigned count = 0;
    if (++count > 32) return;
    FILE *f = std::fopen("ux0:/data/fbo-contract-errors.txt", "a");
    if (f) { std::fputs(message, f); std::fclose(f); }
}

static bool noErrors = true;
static GLuint program = 0;
static GLint position = -1, uv = -1, matrix = -1, color = -1, premultiply = -1;

static bool shaders() {
    GLuint vs = vita_shader_binary::load(GL_VERTEX_SHADER, "app0:/shaders/canvas_v.gxp");
    GLuint fs = vita_shader_binary::load(GL_FRAGMENT_SHADER, "app0:/shaders/solid_f.gxp");
    if (!vs || !fs) return false;
    program = glCreateProgram();
    glAttachShader(program, vs); glAttachShader(program, fs); glLinkProgram(program);
    glDeleteShader(vs); glDeleteShader(fs);
    GLint linked = 0; glGetProgramiv(program, GL_LINK_STATUS, &linked);
    position = glGetAttribLocation(program, "aPos"); uv = glGetAttribLocation(program, "aUV");
    matrix = glGetUniformLocation(program, "wvp"); color = glGetUniformLocation(program, "uColor");
    premultiply = glGetUniformLocation(program, "uRgbPremultiply");
    return linked && position >= 0 && matrix >= 0 && color >= 0;
}

static void solid(int width, int height, float red, float green, float blue) {
    float projection[16] = {};
    projection[0] = 2.f / width; projection[3] = -1.f;
    projection[5] = 2.f / height; projection[7] = -1.f;
    projection[10] = projection[15] = 1.f;
    const float verts[] = {0,0,0,0, float(width),0,1,0,
                          0,float(height),0,1, float(width),float(height),1,1};
    glViewport(0, 0, width, height); glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE);
    glUseProgram(program); glUniformMatrix4fv(matrix, 1, GL_FALSE, projection);
    glUniform4f(color, red, green, blue, 1.f);
    if (premultiply >= 0) glUniform1f(premultiply, 0.f);
    glEnableVertexAttribArray(position);
    glVertexAttribPointer(position, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), verts);
    if (uv >= 0) {
        glEnableVertexAttribArray(uv);
        glVertexAttribPointer(uv, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), verts + 2);
    }
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void checkpoint(int cycle, const char *stage, GLuint framebuffer,
                       GLuint texture, const unsigned char *pixel, GLenum error) {
    noErrors &= error == GL_NO_ERROR;
    FILE *f = std::fopen("ux0:/data/fbo-contract.jsonl", "a");
    if (!f) return;
    std::fprintf(f, "{\"cycle\":%d,\"stage\":\"%s\",\"fb\":%u,\"tex\":%u,"
                   "\"rgba\":[%u,%u,%u,%u],\"gl_error\":%u}\n",
                 cycle, stage, framebuffer, texture, pixel[0], pixel[1],
                 pixel[2], pixel[3], error);
    std::fclose(f);
}

static void swap(int frames) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    for (int i = 0; i < frames; ++i) vglSwapBuffers(GL_FALSE);
}

int main() {
    std::remove("ux0:/data/fbo-contract.jsonl");
    vglInitWithCustomThreshold(0x800000, 960, 544, 48 * 1024 * 1024,
                              0, 24 * 1024 * 1024, 0x8C6000,
                              SCE_GXM_MULTISAMPLE_NONE);
    if (!shaders()) return 3;
    const int side = 512;
    const size_t bytes = side * side * 4;
    unsigned char *pixels = static_cast<unsigned char *>(std::calloc(bytes, 1));
    if (!pixels) return 2;
    bool pass = true;
    unsigned char sample[4] = {};
    for (int cycle = 0; cycle < 32; ++cycle) {
        GLuint fb = 0, tex = 0;
        glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, side, side, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &fb); glBindFramebuffer(GL_FRAMEBUFFER, fb);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, tex, 0);
        pass &= fb != 0 && tex != 0 &&
                glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        checkpoint(cycle, "attached", fb, tex, sample, glGetError());
        solid(side, side, 1, 0, 0);
        glReadPixels(0, 0, side, side, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        std::memcpy(sample, pixels + (side * side / 2) * 4, 4);
        GLenum error = glGetError();
        pass &= error == GL_NO_ERROR && sample[0] == 255 &&
                sample[1] == 0 && sample[2] == 0 && sample[3] == 255;
        checkpoint(cycle, "red-readback", fb, tex, sample, error);

        // Upload CPU-modified content into the recently rendered texture and
        // refresh its FBO attachment, matching the Canvas CPU fallback path.
        for (size_t i = 0; i < bytes; i += 4) {
            pixels[i] = 0; pixels[i+1] = 255; pixels[i+2] = 0; pixels[i+3] = 255;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0); glBindTexture(GL_TEXTURE_2D, tex);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, side, side,
                        GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        glBindFramebuffer(GL_FRAMEBUFFER, fb);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, tex, 0);
        solid(side, side, 0, 0, 1);
        glReadPixels(0, 0, side, side, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        std::memcpy(sample, pixels + (side * side / 2) * 4, 4);
        error = glGetError();
        pass &= error == GL_NO_ERROR && sample[0] == 0 &&
                sample[1] == 0 && sample[2] == 255 && sample[3] == 255;
        checkpoint(cycle, "blue-readback", fb, tex, sample, error);
        swap(8); glDeleteFramebuffers(1, &fb);
        checkpoint(cycle, "framebuffer-retired", fb, tex, sample, glGetError());
        swap(8); glDeleteTextures(1, &tex); swap(4);
    }
    std::free(pixels);
    // Visible control for the Canvas shader independent of FBO readback.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    solid(960, 544, 0, 0, 1);
    vglSwapBuffers(GL_FALSE);
    FILE *result = std::fopen("ux0:/data/fbo-contract-result.json", "w");
    if (result) {
        std::fprintf(result, "{\"complete\":true,\"pass\":%s,\"cycles\":32}\n",
                     pass && noErrors ? "true" : "false");
        std::fclose(result);
    }
    // Let the supervising host collect evidence and stop the owned process.
    for (;;) sceKernelDelayThread(1000000);
}
