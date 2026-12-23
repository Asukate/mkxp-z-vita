#include "runtime.h"
#include "launcher_audio.h"
#include "launcher_bench.h"
#include "release.h"
#include "text_input.h"
#include "view.h"
#include "vita_proto_launcher.h"
#ifdef __vita__
#include <vitaGL.h>
#else
#include <GLES2/gl2.h>
#endif
#include <SDL.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <atomic>
#include <memory>
#include <ctime>
#include <functional>
#ifdef __vita__
#include <psp2/appmgr.h>
#include <psp2/common_dialog.h>
#include <psp2/ctrl.h>
#include "pad_script.h"
#include <psp2/gxm.h>
#include <psp2/ime_dialog.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/sysmodule.h>
#include <psp2/touch.h>
#include <psp2/power.h>
#include <psp2/rtc.h>
#include "input/vita_input.h"
#include "vita_startup_timer.h"
#include "display/gl/program-cache.h"
#include "shader-cache-build-id.h"
#include "display/gl/shader-warmup.h"
#include <sys/stat.h>
#include <sys/time.h>
#include <vector>
#include <string>
extern "C" void glGetProgramBinary(GLuint, GLsizei, GLsizei *, GLenum *, void *);
extern "C" void glProgramBinary(GLuint, GLenum, const void *, GLsizei);
#include <psp2/kernel/sysmem.h>
extern "C" GLboolean vglInitWithCustomSizes(int pool_size, int width, int height,
                                            int ram_pool_size, int cdram_pool_size,
                                            int phycont_pool_size, int cdlg_pool_size,
                                            SceGxmMultisampleMode msaa);

namespace {
bool nativeKeyboardActive = false;
#ifdef __vita__
bool touchDown() {
  SceTouchData data{};
  sceTouchPeek(SCE_TOUCH_PORT_FRONT, &data, 1);
  return data.reportNum > 0;
}
#endif
}

// The pinned vitaGL swap chain composites common dialogs into the displayed
// front buffer, but queues the back buffer next. Use the queued target while
// the native launcher keyboard owns presentation. Other dialogs are unchanged.
// These symbols belong to the pinned vitaGL GXM backend, not its public API.
extern "C" {
extern unsigned int gxm_back_buffer_index;
extern void *gxm_color_surfaces_addr[];
extern SceGxmSyncObject *gxm_sync_objects[];
int __real_sceCommonDialogUpdate(const SceCommonDialogUpdateParam *param);
int __wrap_sceCommonDialogUpdate(const SceCommonDialogUpdateParam *param) {
  if (!nativeKeyboardActive || !param)
    return __real_sceCommonDialogUpdate(param);
  SceCommonDialogUpdateParam queued = *param;
  queued.renderTarget.colorSurfaceData =
      gxm_color_surfaces_addr[gxm_back_buffer_index];
  queued.displaySyncObject = gxm_sync_objects[gxm_back_buffer_index];
  return __real_sceCommonDialogUpdate(&queued);
}
}
#endif

namespace {
using namespace hardrpg;
class Presenter {
  SDL_Window *window = nullptr;
  SDL_GLContext context = nullptr;
  GLuint program = 0, texture = 0, buffer = 0;
  GLint canvasLocation = -1;
  // Scene quads: specialized fast programs (rectangular texture, solid fill,
  // rounded-corner SDF, and single-pass opaque home background), a unit square,
  // and a texture per image.
  GLuint quadProgram = 0, quadTexProgram = 0, quadSolidProgram = 0, bgProgram = 0, bgFadeProgram = 0, unitSquare = 0;
  GLint rectLocation = -1, tintLocation = -1, shapeLocation = -1, solidLocation = -1, quadTextureLocation = -1;
  GLint texRectLocation = -1, texTintLocation = -1, texImageLocation = -1;
  GLint solidRectLocation = -1, solidTintLocation = -1;
  GLint bgHero1Loc = -1, bgModeLoc = -1, bgScrimLoc = -1;
  GLint bgfHero0Loc = -1, bgfHero1Loc = -1, bgfModeLoc = -1, bgfScrimLoc = -1;
  struct Texture {
    GLuint id;
    uint32_t used;
    uint64_t image; // the Image::id its pixels came from
    int width, height;
    bool linear;
  };
  std::map<const Image *, Texture> textures;
  uint32_t frame = 0;
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
public:
  PresentProfile lastProfile;
private:
#endif
  // Linked programs are kept in the engine's program cache, so a launch only
  // compiles them (and only then loads the shader compiler) after an update.
  GLuint link(const char *name, const char *vs, const char *fs, const char *a0, const char *a1) {
#ifdef __vita__
    std::string key(MKXPZ_SHADER_CACHE_BUILD);
    for (const char *part : {name, vs, fs, a0, a1 ? a1 : ""}) {
      key += part;
      key.push_back('\0');
    }
    char path[96];
    std::snprintf(path, sizeof path, "ux0:/data/mkxpz-cache/programs-v1/%08x.bin",
                  unsigned(ProgramCache::checksum(name, std::strlen(name))));
    {
      std::vector<uint8_t> binary;
      if (ProgramCache::load(path, key, binary)) {
        GLuint p = glCreateProgram();
        glProgramBinary(p, 0, binary.data(), binary.size());
        GLint ok = GL_FALSE;
        glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (ok)
          return p;
        glDeleteProgram(p);
      }
    }
#endif
    GLuint vertex = shader(GL_VERTEX_SHADER, vs), fragment = 0;
    try {
      fragment = shader(GL_FRAGMENT_SHADER, fs);
    } catch (...) {
      glDeleteShader(vertex);
      throw;
    }
    GLuint p = glCreateProgram();
    glAttachShader(p, vertex);
    glAttachShader(p, fragment);
    glBindAttribLocation(p, 0, a0);
    if (a1)
      glBindAttribLocation(p, 1, a1);
    glLinkProgram(p);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    GLint ok;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok)
      throw std::runtime_error("Cannot link launcher shader");
#ifdef __vita__
    GLint size = 0;
    glGetProgramiv(p, 0x8741 /* GL_PROGRAM_BINARY_LENGTH */, &size);
    if (size > 0 && unsigned(size) <= ProgramCache::MaxBinary) {
      try {
        std::vector<uint8_t> binary(size);
        GLsizei written = 0;
        GLenum format = 0;
        glGetProgramBinary(p, size, &written, &format, binary.data());
        if (written == size) {
          mkdir("ux0:/data/mkxpz-cache", 0777);
          mkdir("ux0:/data/mkxpz-cache/programs-v1", 0777);
          ProgramCache::save(path, key, binary);
        }
      } catch (const std::bad_alloc &) { /* The cache is optional. */ }
    }
#endif
    return p;
  }
  // One texture per Image object. When its pixels change (a text layer drawn
  // again) the same texture is refilled rather than a new one made: a layer
  // that changes every frame would otherwise fill graphics memory with
  // textures waiting to be freed.
  void uploadTexturePixels(const Image &img) {
    if (!img.rgb565.empty()) {
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, img.width, img.height, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, img.rgb565.data());
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
      lastProfile.uploadBytes += img.rgb565.size() * 2;
#endif
    } else {
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, img.width, img.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
      lastProfile.uploadBytes += img.rgba.size();
#endif
    }
  }
  GLuint textureFor(const Image &img) {
    auto found = textures.find(&img);
    if (found != textures.end()) {
      auto &t = found->second;
      t.used = frame;
      if (t.image == img.id)
        return t.id;
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
      auto up0 = SDL_GetPerformanceCounter();
#endif
      glBindTexture(GL_TEXTURE_2D, t.id);
      if (t.linear != img.linear) {
        const GLint flt = img.linear ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, flt);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, flt);
        t.linear = img.linear;
      }
      // Always replace storage via glTexImage2D rather than glTexSubImage2D:
      // vitaGL's _glTexSubImage2D drains the GPU (glFinish) when a scene write
      // is pending (15-47 ms stall), whereas glTexImage2D allocates fresh storage
      // and defers freeing the old backing store cleanly.
      uploadTexturePixels(img);
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
      ++lastProfile.texRealloc;
      lastProfile.uploadMs += double(SDL_GetPerformanceCounter() - up0) * 1000.0 / SDL_GetPerformanceFrequency();
#endif
      t.image = img.id;
      t.width = img.width;
      t.height = img.height;
      return t.id;
    }
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
    auto up0 = SDL_GetPerformanceCounter();
    ++lastProfile.texNew;
#endif
    GLuint id;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    const GLint flt = img.linear ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, flt);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, flt);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    uploadTexturePixels(img);
    textures[&img] = {id, frame, img.id, img.width, img.height, img.linear};
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
    lastProfile.uploadMs += double(SDL_GetPerformanceCounter() - up0) * 1000.0 / SDL_GetPerformanceFrequency();
#endif
    return id;
  }
  GLuint shader(GLenum type, const char *source) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &source, nullptr);
    glCompileShader(s);
    GLint ok;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char message[1024]{};
      glGetShaderInfoLog(s, sizeof(message), nullptr, message);
      glDeleteShader(s);
      throw std::runtime_error(std::string("Launcher shader: ") + message);
    }
    return s;
  }

public:
  Presenter() {
    try {
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                          SDL_GL_CONTEXT_PROFILE_ES);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
      window = SDL_CreateWindow(
          "HardRPG", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 960, 544,
          SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN_DESKTOP);
      if (!window)
        throw std::runtime_error(SDL_GetError());
#if defined(__vita__) && !defined(HARDRPG_LAUNCHER_FULL_POOL)
      {
        /* vitaGL allocates and maps its whole pool at start-up, which costs
         * about 13 ms per MiB. Left to its defaults it takes all free main
         * memory; the menu draws a handful of textures, so give it a small
         * main-memory pool and all of video memory. vitaGL ignores SDL's own
         * initialization after this one. Multisampling stays as before.
         * 32 MiB is about 0.35 s of the start, but it holds vitaGL's
         * per-frame vertex ring: with a smaller pool the ring lands in
         * video memory or overflows, and carousel frames took 85 ms instead
         * of 27 (measured on the Vita). */
        SceKernelFreeMemorySizeInfo info;
        info.size = sizeof(info);
        sceKernelGetFreeMemorySize(&info);
        /* All launcher geometry is axis-aligned 2D quads with SDF-antialiased
         * rounded corners in the fragment shader, so 4x MSAA adds no visual
         * sharpness while quadrupling fragment shading and tile-resolve cost. */
        vglInitWithCustomSizes(0, 960, 544, 32 * 1024 * 1024, info.size_cdram,
                               1024 * 1024, 0, SCE_GXM_MULTISAMPLE_NONE);
      }
#endif
      context = SDL_GL_CreateContext(window);
      if (!context)
        throw std::runtime_error(SDL_GetError());
#ifdef __vita__
      vitaStartupTimerMark("launcher_gl_ready");
#endif
      SDL_GL_SetSwapInterval(1);
      program = link(
          "launcher-canvas",
          "attribute vec2 position; attribute vec2 texcoord; varying vec2 uv; "
          "void main(){uv=texcoord;gl_Position=vec4(position,0.0,1.0);}",
          "precision mediump float; varying vec2 uv; uniform sampler2D "
          "canvas; void main(){gl_FragColor=texture2D(canvas,uv);}",
          "position", "texcoord");
      canvasLocation = glGetUniformLocation(program, "canvas");
      quadProgram = link(
          "launcher-quad",
          "attribute vec2 corner; uniform vec4 rect; varying vec2 local; "
          "void main(){local=corner;vec2 p=rect.xy+corner*rect.zw;"
          "gl_Position=vec4(p.x/480.0-1.0,1.0-p.y/272.0,0.0,1.0);}",
          "precision mediump float; varying vec2 local; uniform sampler2D image; "
          "uniform vec4 tint; uniform vec3 shape; uniform float solid; "
          "void main(){vec4 c=mix(texture2D(image,local),vec4(1.0),solid);"
          "vec2 p=local*shape.xy; vec2 q=min(p,shape.xy-p); float r=shape.z; float k=1.0;"
          "if(q.x<r&&q.y<r){k=clamp(r+0.5-length(vec2(r,r)-q),0.0,1.0);}"
          "gl_FragColor=vec4(c.rgb*tint.rgb,c.a)*(tint.a*k);}",
          "corner", nullptr);
      rectLocation = glGetUniformLocation(quadProgram, "rect");
      tintLocation = glGetUniformLocation(quadProgram, "tint");
      shapeLocation = glGetUniformLocation(quadProgram, "shape");
      solidLocation = glGetUniformLocation(quadProgram, "solid");
      quadTextureLocation = glGetUniformLocation(quadProgram, "image");
      quadTexProgram = link(
          "launcher-quad-tex",
          "attribute vec2 corner; uniform vec4 rect; varying vec2 local; "
          "void main(){local=corner;vec2 p=rect.xy+corner*rect.zw;"
          "gl_Position=vec4(p.x/480.0-1.0,1.0-p.y/272.0,0.0,1.0);}",
          "precision mediump float; varying vec2 local; uniform sampler2D image; uniform vec4 tint; "
          "void main(){vec4 c=texture2D(image,local);"
          "gl_FragColor=vec4(c.rgb*tint.rgb,c.a)*tint.a;}",
          "corner", nullptr);
      texRectLocation = glGetUniformLocation(quadTexProgram, "rect");
      texTintLocation = glGetUniformLocation(quadTexProgram, "tint");
      texImageLocation = glGetUniformLocation(quadTexProgram, "image");
      quadSolidProgram = link(
          "launcher-quad-solid",
          "attribute vec2 corner; uniform vec4 rect; "
          "void main(){vec2 p=rect.xy+corner*rect.zw;"
          "gl_Position=vec4(p.x/480.0-1.0,1.0-p.y/272.0,0.0,1.0);}",
          "precision mediump float; uniform vec4 tint; "
          "void main(){gl_FragColor=vec4(tint.rgb*tint.a,tint.a);}",
          "corner", nullptr);
      solidRectLocation = glGetUniformLocation(quadSolidProgram, "rect");
      solidTintLocation = glGetUniformLocation(quadSolidProgram, "tint");
      const char *bgVs =
          "attribute vec2 corner; varying vec2 uv; "
          "void main(){uv=corner;gl_Position=vec4(corner.x*2.0-1.0,1.0-corner.y*2.0,0.0,1.0);}";
      bgProgram = link(
          "launcher-bg", bgVs,
          "precision mediump float; varying vec2 uv; uniform sampler2D hero1; "
          "uniform vec4 bgMode; uniform vec4 scrimMode; "
          "void main(){"
          "vec3 ink=vec3(0.02745); vec3 col=ink;"
          "if(bgMode.w>0.002){vec2 g=vec2((uv.x-0.5)*2.0,uv.y*2.0-0.5);"
          "float ga=clamp(1.0-length(g),0.0,1.0)*0.133333*bgMode.w; col=col*(1.0-ga)+vec3(ga);}"
          "if(bgMode.y>0.5){vec4 h=texture2D(hero1,uv); col=mix(col,h.rgb+col*(1.0-h.a),bgMode.z);}"
          "float keep=1.0-scrimMode.z;"
          "if(scrimMode.x>0.002){float b=1.0-uv.y;"
          "float va=1.0-0.45*clamp((b-0.09)*3.030303,0.0,1.0)-0.20*clamp((b-0.42)*3.571429,0.0,1.0)+0.35*clamp((b-0.70)*3.333333,0.0,1.0);"
          "keep*=1.0-va*scrimMode.x;}"
          "if(scrimMode.y>0.002){"
          "float ha=0.45+0.35*clamp(uv.x*2.777778,0.0,1.0)+0.13*clamp((uv.x-0.36)*1.5625,0.0,1.0);"
          "keep*=1.0-ha*scrimMode.y;}"
          "col=mix(ink,col,keep);"
          "float ta=(max(0.0,0.321569-uv.y*2.49902)+max(0.0,uv.y*2.74286-2.46050))*scrimMode.w;"
          "col=mix(col,vec3(0.588235,0.054902,0.149020),ta);"
          "gl_FragColor=vec4(col,1.0);}",
          "corner", nullptr);
      bgHero1Loc = glGetUniformLocation(bgProgram, "hero1");
      bgModeLoc = glGetUniformLocation(bgProgram, "bgMode");
      bgScrimLoc = glGetUniformLocation(bgProgram, "scrimMode");
      bgFadeProgram = link(
          "launcher-bg-fade", bgVs,
          "precision mediump float; varying vec2 uv; uniform sampler2D hero0; uniform sampler2D hero1; "
          "uniform vec4 bgMode; uniform vec4 scrimMode; "
          "void main(){"
          "vec3 ink=vec3(0.02745); vec4 h0=texture2D(hero0,uv); vec3 col=h0.rgb+ink*(1.0-h0.a);"
          "if(bgMode.y>0.5){vec4 h1=texture2D(hero1,uv); col=mix(col,h1.rgb+ink*(1.0-h1.a),bgMode.z);}"
          "float keep=1.0-scrimMode.z;"
          "if(scrimMode.x>0.002){float b=1.0-uv.y;"
          "float va=1.0-0.45*clamp((b-0.09)*3.030303,0.0,1.0)-0.20*clamp((b-0.42)*3.571429,0.0,1.0)+0.35*clamp((b-0.70)*3.333333,0.0,1.0);"
          "keep*=1.0-va*scrimMode.x;}"
          "if(scrimMode.y>0.002){"
          "float ha=0.45+0.35*clamp(uv.x*2.777778,0.0,1.0)+0.13*clamp((uv.x-0.36)*1.5625,0.0,1.0);"
          "keep*=1.0-ha*scrimMode.y;}"
          "col=mix(ink,col,keep);"
          "float ta=(max(0.0,0.321569-uv.y*2.49902)+max(0.0,uv.y*2.74286-2.46050))*scrimMode.w;"
          "col=mix(col,vec3(0.588235,0.054902,0.149020),ta);"
          "gl_FragColor=vec4(col,1.0);}",
          "corner", nullptr);
      bgfHero0Loc = glGetUniformLocation(bgFadeProgram, "hero0");
      bgfHero1Loc = glGetUniformLocation(bgFadeProgram, "hero1");
      bgfModeLoc = glGetUniformLocation(bgFadeProgram, "bgMode");
      bgfScrimLoc = glGetUniformLocation(bgFadeProgram, "scrimMode");
      const GLfloat square[] = {0, 0, 0, 1, 1, 0, 1, 1};
#ifdef __vita__
      vitaStartupTimerMark("launcher_shaders_linked");
#endif
      glGenBuffers(1, &unitSquare);
      glBindBuffer(GL_ARRAY_BUFFER, unitSquare);
      glBufferData(GL_ARRAY_BUFFER, sizeof(square), square, GL_STATIC_DRAW);
      const GLfloat vertices[] = {-1, 1, 0, 0, -1, -1, 0, 1,
                                  1,  1, 1, 0, 1,  -1, 1, 1};
      glGenBuffers(1, &buffer);
      glBindBuffer(GL_ARRAY_BUFFER, buffer);
      glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
      glGenTextures(1, &texture);
      glBindTexture(GL_TEXTURE_2D, texture);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 960, 544, 0, GL_RGBA,
                   GL_UNSIGNED_BYTE, nullptr);
    } catch (...) {
      close();
      throw;
    }
  }
  ~Presenter() { close(); }
  void close() {
    if (context) {
      glFinish();
      if (texture)
        glDeleteTextures(1, &texture);
      if (buffer)
        glDeleteBuffers(1, &buffer);
      if (program)
        glDeleteProgram(program);
      for (auto &t : textures)
        glDeleteTextures(1, &t.second.id);
      textures.clear();
      if (unitSquare)
        glDeleteBuffers(1, &unitSquare);
      if (quadProgram)
        glDeleteProgram(quadProgram);
      if (quadTexProgram)
        glDeleteProgram(quadTexProgram);
      if (quadSolidProgram)
        glDeleteProgram(quadSolidProgram);
      if (bgProgram)
        glDeleteProgram(bgProgram);
      if (bgFadeProgram)
        glDeleteProgram(bgFadeProgram);
      SDL_GL_DeleteContext(context);
    }
    if (window)
      SDL_DestroyWindow(window);
    window = nullptr;
    context = nullptr;
    texture = buffer = program = quadProgram = quadTexProgram = quadSolidProgram = bgProgram = bgFadeProgram = unitSquare = 0;
  }
  void show(const View &v, bool changed, bool keyboard = false) {
    glViewport(0, 0, 960, 544);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glUseProgram(program);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    if (changed)
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 960, 544, GL_RGBA,
                      GL_UNSIGNED_BYTE, v.pixels.data());
    glUniform1i(canvasLocation, 0);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat),
                          nullptr);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat),
                          reinterpret_cast<void *>(2 * sizeof(GLfloat)));
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
#ifdef __vita__
    if (keyboard)
      vglSwapBuffers(GL_TRUE);
    else
#else
    (void)keyboard;
#endif
      SDL_GL_SwapWindow(window);
#ifdef __vita__
    static bool firstFrame = true;
    if (firstFrame) {
      firstFrame = false;
      vitaStartupTimerMark("launcher_first_frame");
    }
#endif
  }
  // Draws the home scene's quads; the canvas texture is not used.
  void showScene(const View &v, bool keyboard = false) {
    ++frame;
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
    lastProfile = PresentProfile{};
    auto s0 = SDL_GetPerformanceCounter();
#endif
    glViewport(0, 0, 960, 544);
    glDisable(GL_DEPTH_TEST);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glActiveTexture(GL_TEXTURE0);
    glBindBuffer(GL_ARRAY_BUFFER, unitSquare);
    glEnableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(GLfloat), nullptr);
    GLuint activeProg = 0, boundTex = 0;
    bool blendOn = false;
    glDisable(GL_BLEND);
    bool scissor = false;
    // Single-pass opaque home background (replaces 5-7 full-screen blended quads).
    if (v.homeBg.active) {
      const auto &bg = v.homeBg;
      const bool has0 = bg.hero0 && !bg.hero0->empty();
      const bool has1 = bg.hero1 && !bg.hero1->empty();
      if (has0) {
        glUseProgram(bgFadeProgram);
        activeProg = bgFadeProgram;
        // Upload both pictures before binding either: textureFor binds the
        // texture it fills to the active unit, so filling the new art after
        // binding the old one put the new art in both samplers, and the
        // first frame of every crossfade showed it in full before the fade
        // began from the old art again.
        GLuint t0 = textureFor(*bg.hero0);
        GLuint t1 = has1 ? textureFor(*bg.hero1) : 0;
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, t0);
        boundTex = t0;
        glUniform1i(bgfHero0Loc, 0);
        if (has1) {
          glActiveTexture(GL_TEXTURE1);
          glBindTexture(GL_TEXTURE_2D, t1);
          glActiveTexture(GL_TEXTURE0);
          glUniform1i(bgfHero1Loc, 1);
        } else {
          glUniform1i(bgfHero1Loc, 0);
        }
        glUniform4f(bgfModeLoc, 1.0f, has1 ? 1.0f : 0.0f, bg.fade, bg.glowAlpha);
        glUniform4f(bgfScrimLoc, bg.scrimV, bg.scrimH, bg.gridDim, bg.tint ? 1.0f : 0.0f);
      } else {
        glUseProgram(bgProgram);
        activeProg = bgProgram;
        GLuint t1 = has1 ? textureFor(*bg.hero1) : texture;
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, t1);
        boundTex = t1;
        glUniform1i(bgHero1Loc, 0);
        glUniform4f(bgModeLoc, 0.0f, has1 ? 1.0f : 0.0f, bg.fade, bg.glowAlpha);
        glUniform4f(bgScrimLoc, bg.scrimV, bg.scrimH, bg.gridDim, bg.tint ? 1.0f : 0.0f);
      }
      glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
      ++lastProfile.quads;
#endif
    }
    for (auto &q : v.scene) {
      if (q.w <= 0 || q.h <= 0 || q.alpha <= 0.002f)
        continue;
      if (q.image && q.image->empty())
        continue;
      bool clip = q.clipTop > 0 || q.clipBottom < 544 || q.clipLeft > 0 || q.clipRight < 960;
      if (clip != scissor) {
        if (clip)
          glEnable(GL_SCISSOR_TEST);
        else
          glDisable(GL_SCISSOR_TEST);
        scissor = clip;
      }
      if (clip)
        glScissor(q.clipLeft, 544 - q.clipBottom, q.clipRight - q.clipLeft, q.clipBottom - q.clipTop);
      const bool rounded = q.radius > 0.01f;
      const bool needBlend = rounded || q.alpha < 0.998f || (q.image && !q.image->opaque);
      if (needBlend != blendOn) {
        if (needBlend)
          glEnable(GL_BLEND);
        else
          glDisable(GL_BLEND);
        blendOn = needBlend;
      }
      if (!rounded && q.image) {
        if (activeProg != quadTexProgram) {
          glUseProgram(quadTexProgram);
          glUniform1i(texImageLocation, 0);
          activeProg = quadTexProgram;
        }
        GLuint tid = textureFor(*q.image);
        if (tid != boundTex) {
          glBindTexture(GL_TEXTURE_2D, tid);
          boundTex = tid;
        }
        glUniform4f(texTintLocation, q.bright, q.bright, q.bright, q.alpha);
        glUniform4f(texRectLocation, q.x, q.y, q.w, q.h);
      } else if (!rounded) {
        if (activeProg != quadSolidProgram) {
          glUseProgram(quadSolidProgram);
          activeProg = quadSolidProgram;
        }
        glUniform4f(solidTintLocation, q.color[0] / 255.0f, q.color[1] / 255.0f, q.color[2] / 255.0f, q.alpha);
        glUniform4f(solidRectLocation, q.x, q.y, q.w, q.h);
      } else {
        if (activeProg != quadProgram) {
          glUseProgram(quadProgram);
          glUniform1i(quadTextureLocation, 0);
          activeProg = quadProgram;
        }
        if (q.image) {
          GLuint tid = textureFor(*q.image);
          if (tid != boundTex) {
            glBindTexture(GL_TEXTURE_2D, tid);
            boundTex = tid;
          }
          glUniform1f(solidLocation, 0.0f);
          glUniform4f(tintLocation, q.bright, q.bright, q.bright, q.alpha);
        } else {
          glUniform1f(solidLocation, 1.0f);
          glUniform4f(tintLocation, q.color[0] / 255.0f, q.color[1] / 255.0f, q.color[2] / 255.0f, q.alpha);
        }
        glUniform4f(rectLocation, q.x, q.y, q.w, q.h);
        glUniform3f(shapeLocation, q.w, q.h, q.radius);
      }
      glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
      ++lastProfile.quads;
#endif
    }
    if (scissor)
      glDisable(GL_SCISSOR_TEST);
    if (blendOn)
      glDisable(GL_BLEND);
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
    auto sDel = SDL_GetPerformanceCounter();
    lastProfile.glDrawMs = double(sDel - s0) * 1000.0 / SDL_GetPerformanceFrequency() - lastProfile.uploadMs;
#endif
    // Textures not drawn for a while (old layers, evicted art) are freed.
    if (frame % 60 == 0)
      for (auto it = textures.begin(); it != textures.end();)
        if (frame - it->second.used > 120) {
          glDeleteTextures(1, &it->second.id);
          it = textures.erase(it);
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
          ++lastProfile.texDeleted;
#endif
        } else
          ++it;
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
    auto sSwap = SDL_GetPerformanceCounter();
    lastProfile.deleteMs = double(sSwap - sDel) * 1000.0 / SDL_GetPerformanceFrequency();
    lastProfile.texTotal = int(textures.size());
#endif
#ifdef __vita__
    if (keyboard)
      vglSwapBuffers(GL_TRUE);
    else
#else
    (void)keyboard;
#endif
      SDL_GL_SwapWindow(window);
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
    lastProfile.swapMs = double(SDL_GetPerformanceCounter() - sSwap) * 1000.0 / SDL_GetPerformanceFrequency();
#endif
  }
#ifdef __vita__
  // paint draws one frame under the keyboard; the CPU canvas by default.
  bool editName(const View &view, const std::string &initial, std::string &out,
                const char *heading = "Rename game", std::function<void()> paint = nullptr) {
    if (!paint)
      paint = [&] { show(view, false, true); };
    bool loaded = sceSysmoduleIsLoaded(SCE_SYSMODULE_IME) < 0;
    if (loaded && sceSysmoduleLoadModule(SCE_SYSMODULE_IME) < 0)
      throw std::runtime_error("Cannot load Vita keyboard");
    bool active = false;
    auto closeKeyboard = [&] {
      if (active) {
        if (sceImeDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_RUNNING)
          sceImeDialogAbort();
        sceImeDialogTerm();
        active = false;
      }
      nativeKeyboardActive = false;
      if (loaded) {
        sceSysmoduleUnloadModule(SCE_SYSMODULE_IME);
        loaded = false;
      }
    };
    try {
      auto title = keyboardText(heading);
      auto text = keyboardText(initial);
      text.resize(129, 0);
      uint16_t resultText[129]{};
      SceImeDialogParam param;
      sceImeDialogParamInit(&param);
      param.type = SCE_IME_TYPE_DEFAULT;
      param.option = SCE_IME_OPTION_NO_AUTO_CAPITALIZATION;
      param.dialogMode = SCE_IME_DIALOG_DIALOG_MODE_WITH_CANCEL;
      param.textBoxMode = SCE_IME_DIALOG_TEXTBOX_MODE_WITH_CLEAR;
      param.title = title.data();
      param.initialText = text.data();
      param.inputTextBuffer = resultText;
      param.maxTextLength = 128;
      glFinish();
      int rc = sceImeDialogInit(&param);
      if (rc < 0)
        throw std::runtime_error("Cannot open Vita keyboard (" +
                                 std::to_string(rc) + ").");
      active = true;
      nativeKeyboardActive = true;
      while (sceImeDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_RUNNING) {
        // Repaint the background before compositing each dialog frame. Reusing
        // buffers with old dialog pixels leaves stale animation positions
        // behind.
        paint();
        sceGxmDisplayQueueFinish();
        SDL_Delay(16);
      }
      SceImeDialogResult result{};
      rc = sceImeDialogGetResult(&result);
      bool accepted = rc >= 0 && result.result == SCE_COMMON_DIALOG_RESULT_OK &&
                      result.button == SCE_IME_DIALOG_BUTTON_ENTER;
      if (accepted)
        out = keyboardResult(resultText, 129);
      closeKeyboard();
      if (rc < 0)
        throw std::runtime_error("Cannot read Vita keyboard result");
      return accepted;
    } catch (...) {
      closeKeyboard();
      throw;
    }
  }
#endif
};
class Input {
  uint32_t previous = 0, repeatAt = 0;
  bool armed = false;
  bool touching = false, dragged = false, homeTouch = false;
  int touchX = 0, touchY = 0, dragY = 0;

public:
  bool touch(UI &ui) {
#ifdef __vita__
    SceTouchData data{};
    sceTouchPeek(SCE_TOUCH_PORT_FRONT, &data, 1);
    bool down = data.reportNum > 0;
    if (ui.homeActive() || homeTouch) {
      // The home screen tracks presses itself: drags, flings and taps.
      int x = down ? data.report[0].x / 2 : touchX, y = down ? data.report[0].y / 2 : touchY;
      bool changed = false;
      if (down && !touching) {
        homeTouch = true;
        changed = ui.homePointer(0, x, y, SDL_GetTicks());
      } else if (down)
        changed = ui.homePointer(1, x, y, SDL_GetTicks());
      else if (touching) {
        homeTouch = false;
        changed = ui.homePointer(2, x, y, SDL_GetTicks());
      }
      touching = down;
      touchX = x;
      touchY = y;
      return changed;
    }
    if (down) {
      int x = data.report[0].x / 2, y = data.report[0].y / 2;
      if (!touching) {
        touchX = x;
        touchY = dragY = y;
        dragged = false;
      } else if (std::abs(y - dragY) >= 24) {
        dragged = true;
        ui.scroll((dragY - y) / 24);
        dragY = y;
        touching = true;
        return true;
      }
    } else if (touching && !dragged) {
      touching = false;
      ui.touch(touchX, touchY);
      return true;
    }
    touching = down;
#else
    (void)ui;
#endif
    return false;
  }

private:
public:
  void reset() {
    previous = repeatAt = 0;
    armed = false;
    touching = dragged = homeTouch = false;
  }
  Button poll(bool &quit) {
    SDL_Event event;
    while (SDL_PollEvent(&event))
      if (event.type == SDL_QUIT)
        quit = true;
#ifdef __vita__
    SceCtrlData pad{};
    peekPad(&pad);
    uint32_t held = pad.buttons;
    if (pad.lx < 80)
      held |= SCE_CTRL_LEFT;
    else if (pad.lx > 176)
      held |= SCE_CTRL_RIGHT;
    if (pad.ly < 80)
      held |= SCE_CTRL_UP;
    else if (pad.ly > 176)
      held |= SCE_CTRL_DOWN;
    static const uint32_t masks[] = {
        SCE_CTRL_UP,     SCE_CTRL_DOWN,     SCE_CTRL_CROSS,
        SCE_CTRL_CIRCLE, SCE_CTRL_SQUARE,   SCE_CTRL_TRIANGLE,
        SCE_CTRL_LEFT,   SCE_CTRL_RIGHT,    SCE_CTRL_START,
        SCE_CTRL_SELECT, SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER};
#else
    const Uint8 *keys = SDL_GetKeyboardState(nullptr);
    uint32_t held = 0;
    const SDL_Scancode codes[] = {
        SDL_SCANCODE_UP,     SDL_SCANCODE_DOWN,  SDL_SCANCODE_RETURN,
        SDL_SCANCODE_ESCAPE, SDL_SCANCODE_SPACE, SDL_SCANCODE_R,
        SDL_SCANCODE_LEFT,   SDL_SCANCODE_RIGHT, SDL_SCANCODE_TAB,
        SDL_SCANCODE_F,      SDL_SCANCODE_Q,     SDL_SCANCODE_E};
    static const uint32_t masks[] = {1,  2,   4,   8,   16,   32,
                                     64, 128, 256, 512, 1024, 2048};
    for (int i = 0; i < 12; ++i)
      if (keys[codes[i]])
        held |= masks[i];
#endif
    const Button buttons[] = {Button::Up,     Button::Down,   Button::Cross,
                              Button::Circle, Button::Square, Button::Triangle,
                              Button::Left,   Button::Right,  Button::Start,
                              Button::Select, Button::L,      Button::R};
    if (!armed) {
      previous = held;
      if (!held)
        armed = true;
      return Button::None;
    }
    auto edge = held & ~previous;
    auto now = SDL_GetTicks();
    if (edge) {
      repeatAt = now + 400;
      previous = held;
      if ((held & masks[10]) && (held & masks[11]))
        return Button::Paths;
      for (int i = 0; i < 12; ++i)
        if (edge & masks[i])
          return confirmSwapped(buttons[i]);
    }
    if (held == previous && (held & (masks[0] | masks[1] | masks[6] | masks[7])) &&
        int32_t(now - repeatAt) >= 0) {
      repeatAt = now + 110;
      return held & masks[0] ? Button::Up : held & masks[1] ? Button::Down : held & masks[6] ? Button::Left : Button::Right;
    }
    previous = held;
    return Button::None;
  }
};

#ifdef __vita__
// The regression bench (tools/regress) queues game keys, one per line, in
// ux0:/data/hardrpg-bench/queue.txt. Each start of the launcher takes the
// first one off the queue before starting it, so a game that crashes is not
// started again, and notes the key and wall time (ms) in launched.txt for
// the in-game driver's launch-to-title time. -1 without a queue.
int benchNextGame(Model &model) {
  const std::string dir = "ux0:/data/hardrpg-bench/";
  std::string queue;
  try {
    queue = readFile(dir + "queue.txt", 64 * 1024);
  } catch (const std::exception &) {
    return -1;
  }
  auto end = queue.find('\n');
  std::string first = queue.substr(0, end);
  while (!first.empty() && (first.back() == '\r' || first.back() == ' '))
    first.pop_back();
  std::string rest = end == std::string::npos ? "" : queue.substr(end + 1);
  try {
    if (rest.find_first_not_of(" \r\n") == std::string::npos)
      std::remove((dir + "queue.txt").c_str());
    else
      atomicWrite(dir + "queue.txt", rest);
  } catch (const std::exception &) {
    return -1; // a queue that cannot shrink would start one game forever
  }
  for (size_t i = 0; i < model.list.size(); ++i)
    if (model.list[i].kind != Kind::Folder && key(model.list[i].node.identity(model.paths)) == first) {
      // The same clock as Ruby's Time.now in the game.
      timeval now{};
      gettimeofday(&now, nullptr);
      try {
        atomicWrite(dir + "launched.txt",
                    first + " " + std::to_string(int64_t(now.tv_sec) * 1000 + now.tv_usec / 1000) + "\n");
      } catch (const std::exception &) {
      }
      return int(i);
    }
  try {
    atomicWrite(dir + "missing-" + first + ".txt", "not in the library\n");
  } catch (const std::exception &) {
  }
  return -1;
}
#endif
} // namespace

bool nativeLauncherDirectBoot() {
  try {
    auto conf = json5pp::parse5(hardrpg::readFile("app0:/mkxp.json", 65536));
    for (auto k : {"gameFolder", "customScript"}) {
      auto i = conf.as_object().find(k);
      if (i != conf.as_object().end() && i->second.is_string() &&
          !i->second.as_string().empty())
        return true;
    }
  } catch (const std::exception &) {
  }
  return false;
}

bool nativeLauncherRequested(int argc, char **argv) {
  for (int i = 1; i < argc; ++i)
    if (!std::strcmp(argv[i], "--hardrpg-play")) {
      // A missing handoff must return to the native menu, never an RGSS stub.
      std::string folder, config;
      std::vector<std::string> rtps;
      std::map<std::string, std::string> roots;
      int version = 0;
      protoLauncherPick(folder, version, rtps, config, roots, false);
      return folder == "app0:/stub";
    }
  return !nativeLauncherDirectBoot();
}
int runNativeLauncher(bool returning) {
  using namespace hardrpg;
  try {
    // Selections are only consumed on an explicit --hardrpg-play boot.
    // A leftover selection cannot silently launch a game on a fresh boot.
    std::remove("ux0:/data/hardrpg/selection.json");
#ifdef __vita__
    vitaStartupTimerMark("launcher_begin");
#endif
#ifdef __vita__
    // Loading the keyboard module takes a moment; do it now, off the UI
    // thread, so the search button opens the keyboard at once.
    {
      auto thread = sceKernelCreateThread("hardrpg_ime_preload", [](SceSize, void *) -> int {
        if (sceSysmoduleIsLoaded(SCE_SYSMODULE_IME) < 0)
          sceSysmoduleLoadModule(SCE_SYSMODULE_IME);
        sceKernelExitDeleteThread(0);
        return 0;
      }, 0x10000100 + 20, 64 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
      if (thread >= 0 && sceKernelStartThread(thread, 0, nullptr) < 0)
        sceKernelDeleteThread(thread);
    }
#endif
#ifdef __vita__
    // A cold start reads the library (about 0.75 s with twenty games) on a
    // worker thread while the screen starts and the splash is up. Until
    // loadHome() joins it, this thread touches no library state.
    UI ui({}, false);
    vitaStartupTimerMark("launcher_ui_built");
    // The library the last scan saw shows at once, and the card is read again
    // on a worker thread into a model of its own, which the home loop takes
    // in when it is done (UI::adoptScan). Without a saved library the scan
    // comes first: under the splash on a cold start, before anything when
    // returning from a game.
    bool quick = false;
    try {
      ui.model.settleActivity(returning);
      quick = ui.showSnapshot();
    } catch (const std::exception &) {
      quick = false;
    }
    vitaStartupTimerMark("launcher_snapshot_shown");
    struct LibraryScan {
      UI *ui;
      Model *fresh;
      std::string error;
      std::atomic<bool> done{false};
      bool hasBenchQueue = false;
      void work() {
        uint32_t from = SDL_GetTicks();
        try {
          if (fresh)
            fresh->refresh();
          else
            ui->scanLibrary();
        } catch (const std::exception &e) {
          error = e.what();
        }
        struct stat st{};
        hasBenchQueue = stat("ux0:/data/hardrpg-bench/queue.txt", &st) == 0;
        vitaStartupTimerMark("launcher_scan_done");
        std::fprintf(stderr, "Launcher library scan: %u ms (%s)\n", unsigned(SDL_GetTicks() - from),
                     fresh ? "behind the saved library" : "before the home screen");
        done = true;
      }
      static int run(SceSize, void *argument) {
        (*static_cast<LibraryScan **>(argument))->work();
        return sceKernelExitThread(0);
      }
    } scan{&ui, nullptr, {}};
    std::unique_ptr<Model> fresh;
    const unsigned scanFrom = ui.model.generation;
    if (quick) {
      fresh.reset(new Model(ui.model.paths, false));
      scan.fresh = fresh.get();
    }
    SceUID scanThread = -1;
    // Whatever happens, the worker is done before the models it uses go.
    struct ScanJoin {
      SceUID &thread;
      ~ScanJoin() {
        if (thread >= 0) {
          sceKernelWaitThreadEnd(thread, nullptr, nullptr);
          sceKernelDeleteThread(thread);
        }
      }
    } scanJoin{scanThread};
    if (!returning || quick) {
      LibraryScan *argument = &scan;
      scanThread = sceKernelCreateThread("hardrpg_library_scan", LibraryScan::run, 0x10000100 + 10,
                                         256 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
      if (scanThread >= 0 && sceKernelStartThread(scanThread, sizeof argument, &argument) < 0) {
        sceKernelDeleteThread(scanThread);
        scanThread = -1;
      }
      if (scanThread < 0)
        scan.work();
    } else
      scan.work();
    // Takes the worker's result in: when it is done, or, with wait, at once.
    auto finishScan = [&](bool wait) {
      if (scanThread < 0 && !fresh)
        return false;
      if (scanThread >= 0) {
        if (!wait && !scan.done)
          return false;
        if (!scan.done) {
          // Logged: a press that has to wait for the library shows as a stall.
          uint32_t waitFrom = SDL_GetTicks();
          sceKernelWaitThreadEnd(scanThread, nullptr, nullptr);
          std::fprintf(stderr, "Launcher waited %u ms for the library scan\n", unsigned(SDL_GetTicks() - waitFrom));
        }
        sceKernelWaitThreadEnd(scanThread, nullptr, nullptr);
        sceKernelDeleteThread(scanThread);
        scanThread = -1;
      }
      if (!scan.error.empty())
        ui.message = scan.error;
      if (fresh) {
        ui.adoptScan(*fresh, scanFrom);
        fresh.reset();
      }
      return true;
    };
#else
    UI ui;
#endif
    UpdateCheck update;
    bool releaseStarted = false;
#ifdef HARDRPG_LAUNCHER_BENCH
    LauncherBench bench;
    bench.load();
#endif
#ifdef __vita__
    // The saves of the game played last are copied to its backups on a
    // worker once the library shows; a launch, the Saves pages and removing
    // a game wait for it first (UI::waitBackground).
    struct BackupSync {
      UI *ui;
      SceUID thread = -1;
      static int run(SceSize, void *argument) {
        (*static_cast<UI **>(argument))->syncReturnedGame();
        return sceKernelExitThread(0);
      }
      void start() {
        wait();
        UI *argument = ui;
        thread = sceKernelCreateThread("hardrpg_save_backups", run, 0x10000100 + 20, 256 * 1024, 0,
                                       SCE_KERNEL_CPU_MASK_USER_2, nullptr);
        if (thread >= 0 && sceKernelStartThread(thread, sizeof argument, &argument) < 0) {
          sceKernelDeleteThread(thread);
          thread = -1;
        }
        if (thread < 0)
          ui->syncReturnedGame();
      }
      void wait() {
        if (thread >= 0) {
          sceKernelWaitThreadEnd(thread, nullptr, nullptr);
          sceKernelDeleteThread(thread);
          thread = -1;
        }
      }
      ~BackupSync() { wait(); }
    } backupSync{&ui};
    ui.waitBackground = [&backupSync] { backupSync.wait(); };
#endif
    // The library is read while the splash is up (a cold start) instead of
    // before the screen shows anything; the splash lasts only that long.
    // Returning from a game has no splash.
    bool homeLoaded = false;
    const bool startRelease = !returning;
    // The list view starts nothing it does not show: its release check
    // waits until the player has been idle a while (see the home loop).
    bool releaseDeferred = false;
    auto loadHome = [&] {
#ifdef __vita__
      if (!quick)
        finishScan(true);
      try {
        if (!quick)
          ui.loadHome();
#else
      try {
        ui.model.settleActivity(returning);
        ui.loadHome();
#endif
#ifdef HARDRPG_LAUNCHER_BENCH
        bench.apply(ui);
        bench.mark("library_ready");
#endif
      } catch (const std::exception &e) {
        ui.message = e.what();
      }
#ifdef __vita__
      vitaStartupTimerMark("launcher_library_ready");
#endif
      if (startRelease && ui.automaticUpdates) {
        if (ui.home.list())
          releaseDeferred = true;
        else {
          update.start();
          releaseStarted = true;
        }
      }
#ifdef __vita__
      ui.model.backendAvailable = [](const Engine &engine) {
        FILE *f = std::fopen(engine.executable, "rb");
        if (!f)
          return false;
        std::fclose(f);
        return true;
      };
      backupSync.start();
#else
      ui.syncReturnedGame();
#endif
      homeLoaded = true;
    };
#ifdef __vita__
    if (returning || quick)
      loadHome();
#else
    if (returning)
      loadHome();
#endif
#ifdef __vita__
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT,
                             SCE_TOUCH_SAMPLING_STATE_START);
#endif
    View view("app0:/font.ttf");
    // The home screen's covers, art and fades are drawn by the GPU.
    view.gpu = true;
    view.preloadCjk();
#ifdef __vita__
    vitaStartupTimerMark("launcher_view_ready");
#endif
    std::fprintf(stderr, "HardRPG native launcher backend\n");
    // Interface sounds and the highlighted game's title music.
    LauncherAudio audio;
    uint32_t launchSoundAt = 0;
    ui.sound = [&](Sound s) {
      audio.play(s);
      if (s == Sound::Launch)
        launchSoundAt = SDL_GetTicks() | 1;
    };
    for (;;) {
      bool quit = false;
      Input input;
      {
        Presenter presenter;
#ifdef __vita__
        vitaStartupTimerMark("launcher_presenter_ready");
#endif
#ifdef __vita__
        // The keyboard is drawn over the screen each frame; every screen
        // is a GPU scene, redrawn as is under it.
        auto keyboard = [&](const std::string &initial, std::string &out, const char *heading) {
          view.draw(ui);
          return presenter.editName(view, initial, out, heading, [&] { presenter.showScene(view, true); });
        };
        ui.enterText = [&](const std::string &heading, const std::string &initial, std::string &out) {
          try {
            bool accepted = keyboard(initial, out, heading.c_str());
            input.reset();
            return accepted;
          } catch (...) {
            input.reset();
            throw;
          }
        };
        ui.editName = [&](const std::string &initial, std::string &name) {
          try {
            bool accepted = keyboard(initial, name, tr("Rename game"));
            // Closing the keyboard must not launch or leave a game.
            input.reset();
            return accepted;
          } catch (...) {
            input.reset();
            throw;
          }
        };
        ui.searchText = [&](const std::string &initial, std::string &out) {
          try {
            bool accepted = keyboard(initial, out, tr("Search games"));
            input.reset();
            return accepted;
          } catch (...) {
            input.reset();
            throw;
          }
        };
#endif
        // An unchanged GPU scene is not drawn again: the screen keeps the
        // last frame, and the GPU rests while nothing moves.
        auto present = [&](bool changed) {
          if (view.gpu) {
            if (changed)
              presenter.showScene(view);
          } else
            presenter.show(view, changed);
        };
        ui.beginLaunch = [&] {
          view.draw(ui);
          present(true);
        };
        // From a saved library the list view needs no splash: it is ready.
#ifdef __vita__
        const bool splash = !returning && !(quick && ui.home.list());
#else
        const bool splash = !returning;
#endif
        if (splash) {
          try {
            // The splash stays up while the library is read and the home
            // screen's first pictures are decoded, and no longer: the list
            // then appears complete. Pictures still loading after 1.5 s
            // appear as they finish. Nothing is presented meanwhile, so the
            // splash stays on screen.
            view.splash("app0:/stub/Graphics/Pictures/hardrpg-splash.png");
            presenter.show(view, true);
#ifdef __vita__
            vitaStartupTimerMark("launcher_splash_shown");
#endif
            auto start = SDL_GetTicks();
            if (!homeLoaded)
              loadHome();
            for (;;) {
              view.draw(ui);
              if (!view.pendingLoads || quit || SDL_GetTicks() - start > 1500)
                break;
              input.poll(quit);
              if (!view.warmGlyphs(12))
                SDL_Delay(8);
            }
          } catch (const std::exception &e) {
            ui.message = e.what();
          }
        }
        if (!homeLoaded)
          loadHome();
        returning = true;
        // The title music follows the highlighted game once it has stayed
        // there a moment, so scrolling past games does not start each one.
        std::string themeWanted, themeAsked;
        uint32_t themeSince = 0, themeCheckedAt = 0;
        unsigned themePreparedGen = ~0u;
        int themePreparedView = -1;
        size_t themePreparedCount = 0;
        launchSoundAt = 0;
        view.draw(ui);
        present(true);
#ifdef __vita__
        vitaStartupTimerMark("launcher_list_shown");
#endif
#ifdef HARDRPG_LAUNCHER_BENCH
        bench.shown();
#endif
        // Sounds are decoded and the music finder set up once the library
        // shows, so they do not hold up its first frame.
#ifdef __vita__
        if (!audio.start("app0:/sfx"))
          std::fprintf(stderr, "Launcher audio unavailable\n");
#endif
        audio.setLevels(ui.effectsVolume, ui.musicVolume);
        // Found title tracks are kept in cache/themes; every listed game's is
        // found in the background, so it is ready before it is highlighted.
        // The list view plays none: themeSources() is empty there.
        bool rtpSearched = !ui.home.list();
        audio.search(ui.model.paths.at("cache/themes"), rtpSearched ? ui.rtpFolders() : std::vector<std::string>{});
        audio.prepare(ui.themeSources());
        themePreparedGen = ui.model.generation;
        themePreparedView = ui.home.view;
        themePreparedCount = ui.model.list.size();
#ifdef HARDRPG_LAUNCHER_BENCH
        bench.mark("audio_ready");
#endif
        uint32_t progressAt = 0;
        ui.progressPump = [&] {
          auto button = input.poll(quit);
          if (quit || button == Button::Circle)
            throw Cancelled("Preparation cancelled.");
          auto now = SDL_GetTicks();
          if (int32_t(now - progressAt) >= 50) {
            progressAt = now;
            view.draw(ui);
            present(true);
          }
        };
        uint32_t lastFrame = SDL_GetTicks();
        // Messages go away on their own a few seconds after they last change.
        std::string shownMessage;
        uint32_t messageAt = 0;
        uint64_t frameStamp = SDL_GetPerformanceCounter();
        uint32_t statsAt = 0;
        int frames = 0;
        double frameSum = 0, frameWorst = 0, drawSum = 0, buildWorst = 0;
        std::string lastClock;
        auto status = [&] {
          // The clock and battery in the home screen's top bar.
#ifdef __vita__
          SceDateTime t{};
          if (sceRtcGetCurrentClockLocalTime(&t) >= 0) {
            char clock[8];
            std::snprintf(clock, sizeof clock, "%02d:%02d", t.hour, t.minute);
            ui.clockText = clock;
            // The time zone, for achievement unlock times: local minus UTC.
            SceDateTime utc{};
            SceRtcTick localTick{}, utcTick{};
            if (sceRtcGetCurrentClock(&utc, 0) >= 0 && sceRtcGetTick(&t, &localTick) >= 0 &&
                sceRtcGetTick(&utc, &utcTick) >= 0) {
              int64_t offset = (int64_t(localTick.tick) - int64_t(utcTick.tick)) / 1000000;
              ui.clockOffset = int((offset + (offset >= 0 ? 30 : -30)) / 60 * 60); // whole minutes
            }
          }
          int battery = scePowerGetBatteryLifePercent();
          ui.batteryPercent = battery >= 0 && battery <= 100 ? battery : -1;
#else
          std::time_t now = std::time(nullptr);
          char clock[8];
          std::strftime(clock, sizeof clock, "%H:%M", std::localtime(&now));
          ui.clockText = clock;
#endif
        };
        status();
        uint32_t lastInputAt = SDL_GetTicks();
        bool gameInfoStarted = false;
        bool newsChecked = false;
#ifdef __vita__
        bool benchChecked = false;
#endif
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
        uint64_t benchPrevSwap = 0;
        bool benchPrevWasMoving = false;
#endif
        while (!quit && !ui.exitRequested && !ui.launchRequested) {
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
          uint64_t loopTop = SDL_GetPerformanceCounter();
          uint64_t tScan0 = loopTop, tScan1 = loopTop, tBench1 = loopTop, tAuto1 = loopTop, tTheme0 = loopTop, tTheme1 = loopTop;
#endif
          auto button = input.poll(quit);
#ifdef HARDRPG_LAUNCHER_BENCH
          if (button == Button::None)
            button = bench.next(ui, view.artLoaderActive());
          if (bench.done()) {
            bench.report(ui, view, view.artLoaderActive(), releaseStarted, releaseDeferred, gameInfoStarted);
            ui.exitRequested = true;
            break;
          }
#endif
#ifdef __vita__
#ifdef HARDRPG_LAUNCHER_BENCH
          tScan0 = SDL_GetPerformanceCounter();
#endif
          // While the library is read again, only moving around uses the
          // saved one; anything else waits for the scan (a second at most).
          bool libraryChanged = false;
          if (scanThread >= 0 || fresh) {
            // Opening and closing the details panel or a menu reads nothing
            // from the library either: waiting for the whole rescan there was
            // the stall after returning from a game.
            bool moving = button == Button::None || button == Button::Up || button == Button::Down ||
                          button == Button::Left || button == Button::Right || button == Button::L ||
                          button == Button::R || button == Button::Circle || button == Button::Square ||
                          button == Button::Triangle || (button == Button::Cross && ui.crossOpensDetails());
            libraryChanged = finishScan(!moving || touchDown());
          }
#ifdef HARDRPG_LAUNCHER_BENCH
          tScan1 = SDL_GetPerformanceCounter();
#endif
#else
          bool libraryChanged = false;
#endif
#ifdef __vita__
          // Regression bench: start the next queued game once the library
          // is read. Nothing happens without the queue file (checked off Core 0
          // during the library scan so normal boots pay zero memory-card I/O).
          if (!benchChecked && scanThread < 0 && !fresh) {
            benchChecked = true;
            int next = scan.hasBenchQueue ? benchNextGame(ui.model) : -1;
            Entry chosen;
            if (next >= 0 && ui.model.enter(ui.model.list[size_t(next)], chosen)) {
              ui.launchingName = chosen.name;
              ui.startGame(chosen);
              continue;
            }
          }
#ifdef HARDRPG_LAUNCHER_BENCH
          tBench1 = SDL_GetPerformanceCounter();
#endif
#endif
          // This version's news, once, on the home screen after an update
          // (never during a regression bench run).
          if (!newsChecked && ui.homeActive()) {
#ifdef __vita__
            const bool benchRun = scan.hasBenchQueue || !benchChecked;
#else
            const bool benchRun = false;
#endif
            if (!benchRun)
              newsChecked = ui.offerNews() || ui.newsSeen == HARDRPG_VERSION_TAG;
          }
          bool touched = input.touch(ui);
          bool serviced = libraryChanged;
          if (button != Button::None || touched)
            lastInputAt = SDL_GetTicks();
          // New games' game info, once the player has settled on the home
          // screen: a quiet lookup on another core (see UI::fetchArtAutomatically).
          // The list view shows none, so it looks nothing up.
          if (!gameInfoStarted && ui.homeActive() && !ui.home.list() && !ui.welcome.active && SDL_GetTicks() - lastInputAt > 2000) {
            gameInfoStarted = true;
            ui.fetchArtAutomatically();
            ui.fetchAchievementsAutomatically();
          }
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
          tAuto1 = SDL_GetPerformanceCounter();
#endif
          if (releaseDeferred && ui.homeActive() && SDL_GetTicks() - lastInputAt > 5000) {
            releaseDeferred = false;
            update.start();
            releaseStarted = true;
          }
          if(ui.checkReleaseRequested) {releaseDeferred=false;update.start();ui.checkReleaseRequested=false;}
          ReleaseNotice notice;
          bool retrieved = false;
          if(update.poll(notice, &retrieved)) {
            ui.offerRelease(notice);
            if(ui.page==Page::Updates)ui.message=!notice.tag.empty()?trf("New release: {}",{notice.tag}):
                std::string(tr(retrieved?"No newer release found.":"Could not check releases. Offline or request failed."));
            serviced=true;
          }
#ifdef __vita__
          if(ui.controlsTesting) {
            ui.controlsSample=vitaReadControls();
            ui.controlsResult=ui.controlsTestState.update(ui.controls,ui.controlsSample);
            serviced=true;
          }
#endif
          if (button == Button::None && !touched)
            serviced = ui.service() || serviced;
#ifdef HARDRPG_LAUNCHER_BENCH
          serviced = bench.takeRedraw() || serviced;
#endif
          serviced = ui.pollArt() || serviced;
          serviced = ui.pollAchievements() || serviced;
          // The size of games new to the library, once the player has settled:
          // later in the list view, which keeps the card to itself longer.
          if (ui.homeActive() && SDL_GetTicks() - lastInputAt > (ui.home.list() ? 5000u : 2000u))
            ui.measureNewSizes();
          serviced = ui.pollSizes() || serviced;
          uint32_t now = SDL_GetTicks();
          double dt = std::min(0.05, (now - lastFrame) / 1000.0);
          lastFrame = now;
          bool moving = ui.animating() || view.animating();
          if (ui.message != shownMessage) {
            shownMessage = ui.message;
            messageAt = now;
          } else if (!shownMessage.empty() && now - messageAt > 4500 && !(ui.artFetch && ui.artFetch->running() && !ui.artQuiet) &&
                     ui.launchingName.empty()) {
            ui.message.clear();
            shownMessage.clear();
            serviced = true;
          }
          if (moving)
            ui.tick(dt);
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
          tTheme0 = SDL_GetPerformanceCounter();
#endif
          if (now - themeCheckedAt >= 100 || button != Button::None || touched) {
            themeCheckedAt = now;
            audio.setLevels(ui.effectsVolume, ui.musicVolume);
            if (!rtpSearched && !ui.home.list()) {
              // Left the list: the music finder gets the RTP folders now.
              rtpSearched = true;
              audio.search(ui.model.paths.at("cache/themes"), ui.rtpFolders());
            }
            auto folder = ui.themeFolder();
            if (folder != themeWanted) {
              themeWanted = folder;
              themeSince = now;
              // Moved away: the music stops now, not when the next is read.
              if (!themeAsked.empty() && themeAsked != folder) {
                audio.theme("");
                themeAsked.clear();
              }
            }
            // Once the highlight has settled; pictures still loading do not hold it up.
            if (themeWanted != themeAsked && !themeWanted.empty() && now - themeSince >= 150 && !ui.animating()) {
              audio.theme(themeWanted);
              themeAsked = themeWanted;
            }
            audio.nearby(ui.themeNearby());
            if (!moving && (themePreparedGen != ui.model.generation || themePreparedView != ui.home.view ||
                            themePreparedCount != ui.model.list.size())) {
              themePreparedGen = ui.model.generation;
              themePreparedView = ui.home.view;
              themePreparedCount = ui.model.list.size();
              audio.prepare(ui.themeSources());
            }
          }
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
          tTheme1 = SDL_GetPerformanceCounter();
#endif
          // Refresh the top bar clock once a minute.
          if (ui.homeActive() && now / 15000 != (now - uint32_t(dt * 1000)) / 15000) {
            auto before = ui.clockText;
            status();
            serviced = serviced || ui.clockText != before;
          }
          if (button != Button::None || touched || serviced || moving) {
            auto actionStart = SDL_GetPerformanceCounter();
            if (button != Button::None)
              ui.action(button);
            auto drawStart = SDL_GetPerformanceCounter();
            view.draw(ui);
            auto built = SDL_GetPerformanceCounter();
            present(true);
            {
              // A frame over 50 ms is logged (at most 30 per session) with
              // where its time went, so a stall can be traced on the device.
              static int slowLogged = 0;
              auto shown = SDL_GetPerformanceCounter();
              double f = double(SDL_GetPerformanceFrequency()) / 1000;
              double total = (shown - actionStart) / f;
#ifdef HARDRPG_LAUNCHER_BENCH
              bench.frame(total, button != Button::None, view.pendingLoads);
              if (bench.stressMode) {
                FrameRecord rec;
                rec.deltaMs = (benchPrevWasMoving && benchPrevSwap) ? (shown - benchPrevSwap) / f : 0.0;
                rec.totalMs = total;
                rec.preLoopMs = (actionStart - loopTop) / f;
                rec.inputMs = (drawStart - actionStart) / f;
                rec.drawMs = (built - drawStart) / f;
                rec.presentMs = (shown - built) / f;
                rec.uploadMs = presenter.lastProfile.uploadMs;
                rec.glDrawMs = presenter.lastProfile.glDrawMs;
                rec.swapMs = presenter.lastProfile.swapMs;
                rec.texNew = presenter.lastProfile.texNew;
                rec.texSub = presenter.lastProfile.texSub;
                rec.texRealloc = presenter.lastProfile.texRealloc;
                rec.quads = presenter.lastProfile.quads;
                rec.uploadBytes = presenter.lastProfile.uploadBytes;
                rec.button = int(button);
                rec.target = ui.home.target;
                rec.layersRebuilt = view.drawProfile.layersRebuilt;
                rec.glyphsRendered = view.drawProfile.glyphsRendered;
                rec.rebuiltNames = view.drawProfile.rebuiltNames;
                if (auto *cur = ui.homeEntry()) {
                  std::string gn = cur->name.substr(0, 28);
                  while (!gn.empty() && (static_cast<unsigned char>(gn.back()) & 0xC0) == 0x80)
                    gn.pop_back();
                  if (!gn.empty() && (static_cast<unsigned char>(gn.back()) & 0x80))
                    gn.pop_back();
                  rec.gameName = std::move(gn);
                }
                if (rec.preLoopMs > 5.0) {
                  char pb[96];
                  std::snprintf(pb, sizeof pb, "scan=%.1f bench=%.1f auto=%.1f theme=%.1f",
                                (tScan1 - tScan0) / f, (tBench1 - tScan1) / f, (tAuto1 - tBench1) / f, (tTheme1 - tTheme0) / f);
                  rec.preDetail = pb;
                }
                rec.dp = view.drawProfile;
                bench.recordStress(rec);
              }
              benchPrevSwap = shown;
              benchPrevWasMoving = moving || (button != Button::None) || touched;
#endif
              if (total > 50 && slowLogged < 30) {
                ++slowLogged;
                std::fprintf(stderr, "Launcher slow frame: %.0f ms (input %.0f, draw %.0f, present %.0f) button=%d\n",
                             total, (drawStart - actionStart) / f, (built - drawStart) / f, (shown - built) / f,
                             int(button));
              }
            }
            if (ui.showFrameTime) {
              // Whole frames (input to vsync) and the part the CPU spent
              // building them; the rest is the GPU and the wait for vsync.
              auto ticks = SDL_GetPerformanceCounter();
              double frameMs = double(ticks - frameStamp) * 1000 / SDL_GetPerformanceFrequency();
              double drawMs = double(built - drawStart) * 1000 / SDL_GetPerformanceFrequency();
              frameStamp = ticks;
              if (frameMs < 250) {
                ++frames;
                frameSum += frameMs;
                frameWorst = std::max(frameWorst, frameMs);
                drawSum += drawMs;
                buildWorst = std::max(buildWorst, drawMs);
              }
              if (now - statsAt >= 500 && frames) {
                char text[96];
                std::snprintf(text, sizeof text, "%.0f fps  %.1f ms  worst %.0f  build %.1f ms, worst %.0f", 1000 * frames / frameSum,
                              frameSum / frames, frameWorst, drawSum / frames, buildWorst);
                ui.frameText = text;
                statsAt = now;
                frames = 0;
                frameSum = frameWorst = drawSum = buildWorst = 0;
              }
            }
          } else {
            present(false);
            frameStamp = SDL_GetPerformanceCounter();
#if defined(__vita__) && defined(HARDRPG_LAUNCHER_BENCH)
            if (bench.stressMode) {
              double preMs = double(frameStamp - loopTop) * 1000.0 / SDL_GetPerformanceFrequency();
              if (preMs > 8.0) {
                FrameRecord rec;
                rec.preLoopMs = preMs;
                rec.target = ui.home.target;
                rec.rebuiltNames = "IDLE_PRELOOP";
                bench.recordStress(rec);
              }
            }
            benchPrevWasMoving = false;
#endif
          }
          // Vsync paces animation; re-check after ui.action/view.draw so a button
          // press starting an animation from idle never sleeps 12 ms before frame 2.
          const bool stillMoving = moving || ui.animating() || view.animating();
          if (!stillMoving) {
            view.warmGlyphs(4);
            SDL_Delay(12);
          }
        }
#ifdef __vita__
        finishScan(true);
        // After an update, compile the engine's shaders here, on the
        // "Starting" screen, instead of during the game's first scenes.
        if (!quit && !ui.exitRequested && ui.launchRequested && engineFor(ui.launchFormat) &&
            std::strcmp(engineFor(ui.launchFormat)->id, "mkxp-z") == 0 && ShaderWarmup::needed()) {
          const int steps = ShaderWarmup::count();
          int failed = 0;
          for (int i = 0; i < steps; ++i) {
            ui.preparationLabel = trf("Preparing graphics for this HardRPG version (only once): {} of {}, {}",
                                      {std::to_string(i + 1), std::to_string(steps), tr(ShaderWarmup::label(i))});
            ui.preparationFraction = double(i) / steps;
            view.draw(ui);
            present(true);
            if (!ShaderWarmup::run(i))
              ++failed;
          }
          ui.preparationLabel = tr("Graphics ready");
          ui.preparationFraction = 1;
          view.draw(ui);
          present(true);
          if (!failed)
            ShaderWarmup::finish();
          else
            std::fprintf(stderr, "Shader warm-up: %d of %d steps failed\n", failed, steps);
        }
#endif
      }
      if (quit || ui.exitRequested) {
        audio.stop();
        return 0;
      }
      // Let the start of the launch sound play while the music fades.
      audio.fadeMusic(300);
      if (launchSoundAt)
        while (int32_t(SDL_GetTicks() - launchSoundAt) < 700)
          SDL_Delay(10);
      audio.stop();
      // All menu GL resources and mounts are closed before LoadExec.
      // Neither Ruby nor OpenAL has been initialized in this process.
#ifdef __vita__
      update.cancel();
      SDL_Quit();
      char play[] = "--hardrpg-play";
      char *args[] = {play, nullptr};
      // The request names its program (a PC-98 game may run on OpenDT or NP2kai).
      const char *program = ui.launchExecutable.c_str();
      int rc = sceAppMgrLoadExec(program, args, nullptr);
      std::fprintf(stderr, "LoadExec failed: %s (%d, 0x%08x)\n", program, rc, unsigned(rc));
      std::remove("ux0:/data/hardrpg/selection.json");
      if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_TIMER |
                   SDL_INIT_EVENTS) < 0)
        return 1;
      ui.launchFailed(rc, program);
#else
      return 0;
#endif
    }
  } catch (const std::exception &e) {
    std::fprintf(stderr, "Native launcher: %s\n", e.what());
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "HardRPG", e.what(),
                             nullptr);
    return 1;
  }
}
