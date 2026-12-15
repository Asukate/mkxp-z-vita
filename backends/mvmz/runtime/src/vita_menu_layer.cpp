#include "vita_menu_layer.h"
#include "vita_rescue.h"

#ifdef HARDRPG_IN_GAME_MENU

#include "vita_shader_binary.h"
#include "vita_render_thread.h"
#include "display/fast-forward.h"
#include "display/vita-stats.h"
#include "vita-clocks.h"
#include "input/vita-keyboard.h"
#include "input/vita_controls.h"
#include "native_launcher/game_menu.h"
#include "native_launcher/i18n.h"
#include "native_launcher/model.h"
#include "native_launcher/view.h"

#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>
#include <psp2/touch.h>
#include <vitaGL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <pwd.h>
#include <string>
#include <vector>

extern "C" void vita_log(const char *msg);

// libcurl references getpwuid for ~/.netrc lookup; provide a weak stub on Vita.
extern "C" __attribute__((weak)) struct passwd *getpwuid(uid_t) { return nullptr; }

namespace {

uint16_t padBits(uint32_t sce) {
    static const uint32_t order[] = {
        SCE_CTRL_CROSS, SCE_CTRL_CIRCLE, SCE_CTRL_SQUARE, SCE_CTRL_TRIANGLE,
        SCE_CTRL_SELECT, SCE_CTRL_START, SCE_CTRL_UP, SCE_CTRL_DOWN,
        SCE_CTRL_LEFT, SCE_CTRL_RIGHT, SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER};
    uint16_t bits = 0;
    for (int i = 0; i < 12; ++i)
        if (sce & order[i])
            bits |= static_cast<uint16_t>(1u << i);
    return bits;
}

void addTouchSample(hardrpg::ControlSample &sample, bool front, bool rear) {
    static bool infoInit = false;
    static SceTouchPanelInfo panelInfo[2]{};
    if (!infoInit) {
        infoInit = true;
        sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
        sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
        sceTouchGetPanelInfo(SCE_TOUCH_PORT_FRONT, &panelInfo[0]);
        sceTouchGetPanelInfo(SCE_TOUCH_PORT_BACK, &panelInfo[1]);
    }
    for (int port = 0; port < 2; ++port) {
        if ((port == 0 && !front) || (port == 1 && !rear)) continue;
        SceTouchData data{};
        if (sceTouchPeek(port == 0 ? SCE_TOUCH_PORT_FRONT : SCE_TOUCH_PORT_BACK, &data, 1) < 0)
            continue;
        const int x0 = panelInfo[port].minAaX;
        const int y0 = panelInfo[port].minAaY;
        const int w = panelInfo[port].maxAaX - x0;
        const int h = panelInfo[port].maxAaY - y0;
        if (w <= 0 || h <= 0) continue;
        auto &contacts = (port == 0) ? sample.front : sample.rear;
        for (unsigned i = 0; i < data.reportNum && i < SCE_TOUCH_MAX_REPORT; ++i) {
            contacts.push_back({data.report[i].id,
                                float(data.report[i].x - x0) / float(w),
                                float(data.report[i].y - y0) / float(h)});
        }
    }
}

hardrpg::ControlSample sampleFrom(const SceCtrlData &pad, bool front, bool rear) {
    hardrpg::ControlSample sample;
    sample.milliseconds = sceKernelGetProcessTimeWide() / 1000;
    sample.buttons = padBits(pad.buttons);
    sample.lx = pad.lx;
    sample.ly = pad.ly;
    sample.rx = pad.rx;
    sample.ry = pad.ry;
    addTouchSample(sample, front, rear);
    return sample;
}

std::string readTextFile(const std::string &path) {
    std::string out;
    if (FILE *f = std::fopen(path.c_str(), "rb")) {
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0)
            out.append(buf, n);
        std::fclose(f);
    }
    return out;
}

vita_menu::Settings settingsFromJsonValue(const json5pp::value &v) {
    vita_menu::Settings out;
    if (!v.is_object()) return out;
    const auto &o = v.as_object();
    auto readBool = [&](const char *k, bool &dst) {
        auto it = o.find(k);
        if (it != o.end() && it->second.is_boolean())
            dst = it->second.as_boolean();
    };
    auto readInt = [&](const char *k, int &dst, int lo, int hi) {
        auto it = o.find(k);
        if (it != o.end() && it->second.is_integer()) {
            const int val = static_cast<int>(it->second.as_integer());
            if (val >= lo && val <= hi) dst = val;
        }
    };
    readBool("fixedAspectRatio", out.fixedAspectRatio);
    readBool("integerScalingActive", out.integerScalingActive);
    readBool("fastForward", out.fastForward);
    readBool("crashRescue", out.crashRescue);
    readBool("powerSaving", out.powerSaving);
    readBool("powerLog", out.powerLog);
    readInt("smoothScaling", out.smoothScaling, 0, 5);
    readInt("performanceMetrics", out.performanceMetrics, 0, 3);
    readInt("audioBoost", out.audioBoost, 100, 400);
    if (hardrpg::filterIndex(json5pp::value(json5pp::value::integer_type(out.smoothScaling))) < 0)
        out.smoothScaling = hardrpg::filterDefault;
    return out;
}

// Convert USB HID / SDL scancode to browser DOM keyCode for RPG Maker MV/MZ.
int usbScancodeToDomKeyCode(int sc) {
    if (sc >= 4 && sc <= 29) return 65 + (sc - 4);       // A..Z
    if (sc >= 30 && sc <= 38) return 49 + (sc - 30);     // 1..9
    if (sc == 39) return 48;                              // 0
    if (sc >= 58 && sc <= 69) return 112 + (sc - 58);    // F1..F12
    switch (sc) {
    case 40: return 13;   // Enter
    case 41: return 27;   // Escape
    case 42: return 8;    // Backspace
    case 43: return 9;    // Tab
    case 44: return 32;   // Space
    case 45: return 189;  // -
    case 46: return 187;  // =
    case 47: return 219;  // [
    case 48: return 221;  // ]
    case 49: return 220;  // '\'
    case 51: return 186;  // ;
    case 52: return 222;  // '
    case 53: return 192;  // `
    case 54: return 188;  // ,
    case 55: return 190;  // .
    case 56: return 191;  // /
    case 57: return 20;   // CapsLock
    case 73: return 45;   // Insert
    case 74: return 36;   // Home
    case 75: return 33;   // PageUp
    case 76: return 46;   // Delete
    case 77: return 35;   // End
    case 78: return 34;   // PageDown
    case 79: return 39;   // Right
    case 80: return 37;   // Left
    case 81: return 40;   // Down
    case 82: return 38;   // Up
    case 88: return 13;   // NumEnter
    case 89: return 97;   // Num1
    case 90: return 98;   // Num2
    case 91: return 99;   // Num3
    case 92: return 100;  // Num4
    case 93: return 101;  // Num5
    case 94: return 102;  // Num6
    case 95: return 103;  // Num7
    case 96: return 104;  // Num8
    case 97: return 105;  // Num9
    case 98: return 96;   // Num0
    case 224: case 228: return 17; // Ctrl
    case 225: case 229: return 16; // Shift
    case 226: case 230: return 18; // Alt
    default: return 0;
    }
}

// ---- GPU shader helper for 960x544 premultiplied UI quads -------------------
struct UiPrograms {
    GLuint texProg = 0;
    GLint texWvp = -1, texPos = -1, texUv = -1, texAlpha = -1, texPremul = -1;
    GLuint solidProg = 0;
    GLint solidWvp = -1, solidPos = -1, solidColor = -1, solidPremul = -1;
    bool tried = false;

    bool ensure() {
        if (tried) return texProg != 0 && solidProg != 0;
        tried = true;
        auto link = [](const char *vsPath, const char *fsPath) -> GLuint {
            GLuint vs = vita_shader_binary::load(GL_VERTEX_SHADER, vsPath);
            GLuint fs = vita_shader_binary::load(GL_FRAGMENT_SHADER, fsPath);
            if (!vs || !fs) {
                if (vs) glDeleteShader(vs);
                if (fs) glDeleteShader(fs);
                return 0;
            }
            GLuint p = glCreateProgram();
            glAttachShader(p, vs);
            glAttachShader(p, fs);
            glLinkProgram(p);
            glDeleteShader(vs);
            glDeleteShader(fs);
            GLint ok = 0;
            glGetProgramiv(p, GL_LINK_STATUS, &ok);
            if (!ok) {
                glDeleteProgram(p);
                return 0;
            }
            return p;
        };
        texProg = link("app0:/shaders/canvas_v.gxp", "app0:/shaders/texture_f.gxp");
        solidProg = link("app0:/shaders/canvas_v.gxp", "app0:/shaders/solid_f.gxp");
        if (texProg) {
            texWvp = glGetUniformLocation(texProg, "wvp");
            texPos = glGetAttribLocation(texProg, "aPos");
            texUv = glGetAttribLocation(texProg, "aUV");
            texAlpha = glGetUniformLocation(texProg, "uAlpha");
            texPremul = glGetUniformLocation(texProg, "uRgbPremultiply");
            glUseProgram(texProg);
            glUniform1i(glGetUniformLocation(texProg, "uTex"), 0);
        }
        if (solidProg) {
            solidWvp = glGetUniformLocation(solidProg, "wvp");
            solidPos = glGetAttribLocation(solidProg, "aPos");
            solidColor = glGetUniformLocation(solidProg, "uColor");
            solidPremul = glGetUniformLocation(solidProg, "uRgbPremultiply");
        }
        if (!texProg || !solidProg)
            vita_log("[menu] GPU UI shader link failed\n");
        return texProg != 0 && solidProg != 0;
    }

    void drawSolid(const float proj[16], float x, float y, float w, float h,
                   float r, float g, float b, float a) const {
        if (w <= 0.f || h <= 0.f || a <= 0.001f || !solidProg) return;
        glUseProgram(solidProg);
        glUniformMatrix4fv(solidWvp, 1, GL_FALSE, proj);
        glUniform4f(solidColor, r, g, b, a);
        if (solidPremul >= 0) glUniform1f(solidPremul, 0.0f);
        const float verts[4 * 2] = {
            x,     y,
            x + w, y,
            x,     y + h,
            x + w, y + h,
        };
        glEnableVertexAttribArray(solidPos);
        glVertexAttribPointer(solidPos, 2, GL_FLOAT, GL_FALSE, 8, verts);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }

    void drawTexPart(const float proj[16], GLuint tex,
                     float x, float y, float w, float h,
                     float u0, float v0, float u1, float v1,
                     float alpha) const {
        if (w <= 0.f || h <= 0.f || alpha <= 0.001f || !tex || !texProg) return;
        glUseProgram(texProg);
        glUniformMatrix4fv(texWvp, 1, GL_FALSE, proj);
        glUniform1f(texAlpha, alpha);
        if (texPremul >= 0) glUniform1f(texPremul, 0.0f);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex);
        const float verts[4 * 4] = {
            x,     y,     u0, v0,
            x + w, y,     u1, v0,
            x,     y + h, u0, v1,
            x + w, y + h, u1, v1,
        };
        glEnableVertexAttribArray(texPos);
        glEnableVertexAttribArray(texUv);
        glVertexAttribPointer(texPos, 2, GL_FLOAT, GL_FALSE, 16, verts);
        glVertexAttribPointer(texUv, 2, GL_FLOAT, GL_FALSE, 16, verts + 2);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
};

UiPrograms g_uiProg;

float cornerCover(float px, float py, float r) {
    const float dx = r - px;
    const float dy = r - py;
    return std::max(0.f, std::min(1.f, r + 0.5f - std::sqrt(dx * dx + dy * dy)));
}

struct GlOverlayTex {
    GLuint id = 0;
    uint64_t imageId = 0;
    int w = 0, h = 0;
    int x = 0, y = 0;
    bool shown = false;
    float alpha = 1.0f;

    void set(const hardrpg::Image &img, int px, int py) {
        if (img.empty()) {
            shown = false;
            return;
        }
        x = px;
        y = py;
        shown = true;
        if (id && imageId == img.id && w == img.width && h == img.height)
            return;
        // Input handling and the stats timer call this on the game thread
        // while Core 1 draws the previous frame: a texture upload there
        // changed the bound texture under the game picture (giant counter,
        // flashes) and could crash vitaGL. Every GL call runs on Core 1.
        vita_render_thread::runSync([&] { upload(img); });
    }

    void upload(const hardrpg::Image &img) {
        if (!id) glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, img.width, img.height, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
        imageId = img.id;
        w = img.width;
        h = img.height;
    }

    void hide() { shown = false; }

    void release() {
        if (id) {
            vita_render_thread::runSync([&] { glDeleteTextures(1, &id); });
            id = 0;
        }
        imageId = 0;
        w = h = 0;
        shown = false;
    }

    void draw(const float proj[16]) const {
        if (!shown || !id || w <= 0 || h <= 0) return;
        g_uiProg.drawTexPart(proj, id, float(x), float(y), float(w), float(h),
                             0.f, 0.f, 1.f, 1.f, alpha);
    }
};

struct MenuQuadPainter {
    struct CachedTex {
        GLuint id = 0;
        uint64_t imageId = 0;
        int radius = -1;
        uint32_t used = 0;
    };
    std::map<const hardrpg::Image *, CachedTex> images;
    std::map<uint64_t, GLuint> discs;
    uint32_t frame = 0;

    GLuint textureFor(const hardrpg::Image &img, int radius) {
        CachedTex &t = images[&img];
        t.used = frame;
        if (t.id && t.imageId == img.id && t.radius == radius)
            return t.id;
        if (!t.id) glGenTextures(1, &t.id);
        glBindTexture(GL_TEXTURE_2D, t.id);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (radius <= 0) {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, img.width, img.height, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
        } else {
            std::vector<uint8_t> tmp(img.rgba);
            const float rf = float(radius);
            for (int row = 0; row < img.height; ++row) {
                const float qy = std::min(row + 0.5f, img.height - row - 0.5f);
                if (qy >= rf) continue;
                uint8_t *line = tmp.data() + size_t(row) * img.width * 4;
                for (int col = 0; col < img.width; ++col) {
                    const float qx = std::min(col + 0.5f, img.width - col - 0.5f);
                    if (qx >= rf) continue;
                    const float c = cornerCover(qx, qy, rf);
                    uint8_t *px = line + size_t(col) * 4;
                    px[0] = static_cast<uint8_t>(px[0] * c + 0.5f);
                    px[1] = static_cast<uint8_t>(px[1] * c + 0.5f);
                    px[2] = static_cast<uint8_t>(px[2] * c + 0.5f);
                    px[3] = static_cast<uint8_t>(px[3] * c + 0.5f);
                }
            }
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, img.width, img.height, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, tmp.data());
        }
        t.imageId = img.id;
        t.radius = radius;
        return t.id;
    }

    GLuint discFor(int r, int r8, int g8, int b8) {
        const uint64_t key = (static_cast<uint64_t>(r) << 32) |
                             (static_cast<uint64_t>(r8 & 0xFF) << 16) |
                             (static_cast<uint64_t>(g8 & 0xFF) << 8) |
                             static_cast<uint64_t>(b8 & 0xFF);
        auto it = discs.find(key);
        if (it != discs.end()) return it->second;
        const int sz = 2 * r;
        std::vector<uint8_t> buf(size_t(sz) * sz * 4, 0);
        for (int y = 0; y < sz; ++y) {
            const float qy = std::min(y + 0.5f, sz - y - 0.5f);
            for (int x = 0; x < sz; ++x) {
                const float qx = std::min(x + 0.5f, sz - x - 0.5f);
                const float cov = cornerCover(qx, qy, float(r));
                const uint8_t a = static_cast<uint8_t>(cov * 255.f + 0.5f);
                uint8_t *p = &buf[(size_t(y) * sz + x) * 4];
                // Premultiplied RGB so texture_f.gxp un-premultiplies to exact (r8, g8, b8).
                p[0] = static_cast<uint8_t>((r8 * a + 127) / 255);
                p[1] = static_cast<uint8_t>((g8 * a + 127) / 255);
                p[2] = static_cast<uint8_t>((b8 * a + 127) / 255);
                p[3] = a;
            }
        }
        GLuint tex = 0;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, sz, sz, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, buf.data());
        discs[key] = tex;
        return tex;
    }

    void drawRounded(const float proj[16], float x, float y, float w, float h,
                     float radius, int r8, int g8, int b8, float alpha) {
        const float rf = r8 / 255.f, gf = g8 / 255.f, bf = b8 / 255.f;
        const int r = static_cast<int>(std::min(radius, std::min(w, h) * 0.5f) + 0.5f);
        if (r <= 0) {
            g_uiProg.drawSolid(proj, x, y, w, h, rf, gf, bf, alpha);
            return;
        }
        const GLuint d = discFor(r, r8, g8, b8);
        const float R = float(r);
        g_uiProg.drawTexPart(proj, d, x, y, R, R, 0.f, 0.f, 0.5f, 0.5f, alpha);
        g_uiProg.drawTexPart(proj, d, x + w - R, y, R, R, 0.5f, 0.f, 1.f, 0.5f, alpha);
        g_uiProg.drawTexPart(proj, d, x, y + h - R, R, R, 0.f, 0.5f, 0.5f, 1.f, alpha);
        g_uiProg.drawTexPart(proj, d, x + w - R, y + h - R, R, R, 0.5f, 0.5f, 1.f, 1.f, alpha);
        if (w > 2.f * R) {
            g_uiProg.drawSolid(proj, x + R, y, w - 2.f * R, R, rf, gf, bf, alpha);
            g_uiProg.drawSolid(proj, x + R, y + h - R, w - 2.f * R, R, rf, gf, bf, alpha);
        }
        if (h > 2.f * R) {
            g_uiProg.drawSolid(proj, x, y + R, w, h - 2.f * R, rf, gf, bf, alpha);
        }
    }

    void draw(const float proj[16], const hardrpg::View &view) {
        ++frame;
        if (!g_uiProg.ensure()) return;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, 960, 544);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                            GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

        // Soft dark glass scrim over the frozen game frame.
        g_uiProg.drawSolid(proj, 0.f, 0.f, 960.f, 544.f, 0.03f, 0.03f, 0.04f, 0.68f);

        bool clipping = false;
        for (const auto &q : view.scene) {
            if (q.w <= 0.f || q.h <= 0.f || q.alpha <= 0.002f) continue;
            if (q.image && q.image->empty()) continue;

            const bool clip = (q.clipTop > 0 || q.clipBottom < 544 ||
                               q.clipLeft > 0 || q.clipRight < 960);
            if (clip != clipping) {
                if (clip) glEnable(GL_SCISSOR_TEST);
                else glDisable(GL_SCISSOR_TEST);
                clipping = clip;
            }
            if (clip) {
                const int cx = std::max(0, q.clipLeft);
                const int cw = std::max(0, std::min(960, q.clipRight) - cx);
                const int ct = std::max(0, q.clipTop);
                const int cb = std::min(544, q.clipBottom);
                const int ch = std::max(0, cb - ct);
                glScissor(cx, 544 - cb, cw, ch);
            }

            if (q.image) {
                const hardrpg::Image &img = *q.image;
                const int r = static_cast<int>(q.radius * img.width / q.w + 0.5f);
                const GLuint tex = textureFor(img, r);
                g_uiProg.drawTexPart(proj, tex, q.x, q.y, q.w, q.h,
                                     0.f, 0.f, 1.f, 1.f, q.alpha);
                if (q.bright < 0.99f) {
                    const float dim = (1.f - std::max(0.f, q.bright)) * q.alpha;
                    g_uiProg.drawSolid(proj, q.x, q.y, q.w, q.h, 0.f, 0.f, 0.f, dim);
                }
            } else {
                drawRounded(proj, q.x, q.y, q.w, q.h, q.radius,
                            q.color[0], q.color[1], q.color[2], q.alpha);
            }
        }
        if (clipping) glDisable(GL_SCISSOR_TEST);

        if (frame % 60 == 0) {
            for (auto it = images.begin(); it != images.end();) {
                if (frame - it->second.used > 120) {
                    if (it->second.id) glDeleteTextures(1, &it->second.id);
                    it = images.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    void release() {
        glFinish();
        for (auto &kv : images)
            if (kv.second.id) glDeleteTextures(1, &kv.second.id);
        images.clear();
        for (auto &kv : discs)
            if (kv.second) glDeleteTextures(1, &kv.second);
        discs.clear();
    }
};

// Persistent runtime state for controls, fast-forward, glass keyboard, and overlays.
hardrpg::ControlProfile g_profile;
hardrpg::ControlState g_controlState;
hardrpg::FastForward g_fastForward;
hardrpg::GameKeyboard g_keyboard;

GlOverlayTex g_borderIconsTex;
GlOverlayTex g_ffBadgeTex;
GlOverlayTex g_statsPanelTex;
GlOverlayTex g_cursorTex;
GlOverlayTex g_touchButtonTex[2];
hardrpg::Image g_cursorImg;
VitaStats g_deviceStats; // its CPU row reads the thread that draws the overlay (the game's)
GlOverlayTex g_kbPanelTex;
GlOverlayTex g_kbPreviewTex;
std::map<uint64_t, GLuint> g_overlayDiscs;
int g_lastBorderGameX = -1;
bool g_lastBorderLit = false;
bool g_lastBorderKbOpen = false;
int g_lastFfGameX = -1;
std::unique_ptr<hardrpg::View> g_uiView;
bool g_uiViewFailed = false;
bool g_kbPrevTouch = false;

hardrpg::View *ensureUiView() {
    if (!g_uiView && !g_uiViewFailed) {
        try {
            hardrpg::useLauncherLanguage();
            g_uiView.reset(new hardrpg::View("app0:/font.ttf"));
        } catch (...) {
            g_uiViewFailed = true;
            return nullptr;
        }
    }
    return g_uiView.get();
}

GLuint overlayDiscFor(int r, int r8, int g8, int b8) {
    const uint64_t key = (static_cast<uint64_t>(r) << 32) |
                         (static_cast<uint64_t>(r8 & 0xFF) << 16) |
                         (static_cast<uint64_t>(g8 & 0xFF) << 8) |
                         static_cast<uint64_t>(b8 & 0xFF);
    auto it = g_overlayDiscs.find(key);
    if (it != g_overlayDiscs.end()) return it->second;
    const int sz = 2 * r;
    std::vector<uint8_t> buf(size_t(sz) * sz * 4, 0);
    for (int y = 0; y < sz; ++y) {
        const float qy = std::min(y + 0.5f, sz - y - 0.5f);
        for (int x = 0; x < sz; ++x) {
            const float qx = std::min(x + 0.5f, sz - x - 0.5f);
            const float cov = cornerCover(qx, qy, float(r));
            const uint8_t a = static_cast<uint8_t>(cov * 255.f + 0.5f);
            uint8_t *p = &buf[(size_t(y) * sz + x) * 4];
            p[0] = static_cast<uint8_t>((r8 * a + 127) / 255);
            p[1] = static_cast<uint8_t>((g8 * a + 127) / 255);
            p[2] = static_cast<uint8_t>((b8 * a + 127) / 255);
            p[3] = a;
        }
    }
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, sz, sz, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, buf.data());
    g_overlayDiscs[key] = tex;
    return tex;
}

void drawOverlayRounded(const float proj[16], float x, float y, float w, float h,
                        float radius, int r8, int g8, int b8, float alpha) {
    const float rf = r8 / 255.f, gf = g8 / 255.f, bf = b8 / 255.f;
    const int r = static_cast<int>(std::min(radius, std::min(w, h) * 0.5f) + 0.5f);
    if (r <= 0) {
        g_uiProg.drawSolid(proj, x, y, w, h, rf, gf, bf, alpha);
        return;
    }
    const GLuint d = overlayDiscFor(r, r8, g8, b8);
    const float R = float(r);
    g_uiProg.drawTexPart(proj, d, x, y, R, R, 0.f, 0.f, 0.5f, 0.5f, alpha);
    g_uiProg.drawTexPart(proj, d, x + w - R, y, R, R, 0.5f, 0.f, 1.f, 0.5f, alpha);
    g_uiProg.drawTexPart(proj, d, x, y + h - R, R, R, 0.f, 0.5f, 0.5f, 1.f, alpha);
    g_uiProg.drawTexPart(proj, d, x + w - R, y + h - R, R, R, 0.5f, 0.5f, 1.f, 1.f, alpha);
    if (w > 2.f * R) {
        g_uiProg.drawSolid(proj, x + R, y, w - 2.f * R, R, rf, gf, bf, alpha);
        g_uiProg.drawSolid(proj, x + R, y + h - R, w - 2.f * R, R, rf, gf, bf, alpha);
    }
    if (h > 2.f * R) {
        g_uiProg.drawSolid(proj, x, y + R, w, h - 2.f * R, rf, gf, bf, alpha);
    }
}

} // namespace

// Launcher's Controls Tester calls this symbol directly.
hardrpg::ControlSample vitaReadControls(bool front, bool rear, bool) {
    SceCtrlData pad{};
    sceCtrlPeekBufferPositive(0, &pad, 1);
    return sampleFrom(pad, front, rear);
}

namespace vita_menu {

Settings parseSettingsJson(const std::string &json) {
    if (json.empty()) return {};
    try {
        return settingsFromJsonValue(json5pp::parse5(json));
    } catch (...) {
        return {};
    }
}

Settings loadSettings(const std::string &gameKey) {
    auto merged = json5pp::object({});
    std::vector<std::string> paths;
    paths.push_back("ux0:/data/hardrpg/launcher-config.json");
    if (gameKey.size() == 16)
        paths.push_back("ux0:/data/hardrpg/config/" + gameKey + ".json");
    for (const auto &p : paths) {
        const std::string text = readTextFile(p);
        if (text.empty()) continue;
        try {
            auto v = json5pp::parse5(text);
            if (v.is_object()) {
                for (const auto &kv : v.as_object())
                    merged.as_object()[kv.first] = kv.second;
            }
        } catch (...) {
        }
    }
    return settingsFromJsonValue(merged);
}

void loadControlProfile(const std::string &gameKey) {
    g_profile = {};
    g_controlState.reset();
    if (gameKey.size() != 16) return;
    const std::string text = readTextFile("ux0:/data/hardrpg/controls/" + gameKey + ".json");
    if (text.empty()) return;
    try {
        g_profile = hardrpg::ControlProfile::parse(json5pp::parse5(text));
        hardrpg::adaptControlsForWeb(g_profile);
    } catch (...) {
        g_profile = {};
    }
}

bool customControlsEnabled() { return g_profile.enabled; }

void resetControls() { g_controlState.reset(); }

bool pointerCursorWanted() {
    return g_profile.enabled &&
           (g_profile.rear == 2 || g_profile.rightStick == hardrpg::RightStickPointer);
}

bool profileUsesFrontTouch() { return g_profile.enabled && g_profile.front != 0; }
void syncPointer(float u, float v) { g_controlState.setPointer(u, v); }
TouchTap frontTouchGesture(uint64_t ms, const TouchPoint *points, int count, bool reset) {
    static hardrpg::TouchGesture gesture;
    if (reset) gesture.reset();
    std::vector<hardrpg::ControlContact> contacts;
    for (int i = 0; i < count; ++i) contacts.push_back({points[i].id, points[i].x, points[i].y});
    const auto g = gesture.update(ms, contacts);
    TouchTap t;
    t.down = g.down;
    t.cancel = g.cancel;
    t.active = gesture.active();
    t.x = g.x;
    t.y = g.y;
    return t;
}

MappedInput pollMappedControls(const SceCtrlData &pad, bool frontTouch, bool rearTouch,
                               const GameRect *game) {
    MappedInput out;
    auto sample = sampleFrom(pad, frontTouch, rearTouch);
    if (game && game->w > 0.f && game->h > 0.f && g_profile.front < 4) {
        for (auto &c : sample.front) {
            c.x = (c.x * 960.f - game->x) / game->w;
            c.y = (c.y * 544.f - game->y) / game->h;
        }
    }
    auto res = g_controlState.update(g_profile, sample);
    const auto &a = res.actions;
    const auto &k = res.keys;
    auto pushUnique = [&](int code) {
        if (code <= 0) return;
        if (std::find(out.keyCodes.begin(), out.keyCodes.end(), code) == out.keyCodes.end())
            out.keyCodes.push_back(code);
    };
    if (a[8]) pushUnique(38);   // UP
    if (a[2]) pushUnique(40);   // DOWN
    if (a[4]) pushUnique(37);   // LEFT
    if (a[6]) pushUnique(39);   // RIGHT
    if (a[13]) pushUnique(13);  // C / Confirm -> Enter
    if (a[12]) pushUnique(27);  // B / Cancel -> Escape
    if (a[11]) pushUnique(16);  // A / Run -> Shift
    if (a[14]) pushUnique(88);  // X -> X
    if (a[15]) pushUnique(83);  // Y -> S
    if (a[16]) pushUnique(68);  // Z -> D
    if (a[17]) pushUnique(33);  // L -> PageUp
    if (a[18]) pushUnique(34);  // R -> PageDown
    if (a[21]) pushUnique(16);  // SHIFT
    if (a[22]) pushUnique(17);  // CTRL
    if (a[23]) pushUnique(18);  // ALT
    if (a[25]) pushUnique(116); // F5
    if (a[26]) pushUnique(117); // F6
    if (a[27]) pushUnique(118); // F7
    if (a[28]) pushUnique(119); // F8
    if (a[29]) pushUnique(120); // F9
    out.fastForward = a[hardrpg::controlFastForward];
    out.pointer = res.pointer;
    out.px = res.x;
    out.py = res.y;
    out.mouseLeft = a[38];
    out.mouseRight = a[40];
    for (size_t sc = 0; sc < k.size(); ++sc) {
        if (!k[sc]) continue;
        const int dom = usbScancodeToDomKeyCode(static_cast<int>(sc));
        if (dom > 0) pushUnique(dom);
    }
    return out;
}

void setFastForwardAllowed(bool allowed) { g_fastForward.allowed = allowed; }
bool updateFastForward(bool l, bool r, bool startOrSelect, bool mappedFf) {
    return g_fastForward.update(l, r, startOrSelect, mappedFf);
}
bool fastForwardActive() { return g_fastForward.active; }

void updateBorderIcons(int gameX, bool menuLit) {
    const bool kbOpen = g_keyboard.visible();
    if (gameX == g_lastBorderGameX && menuLit == g_lastBorderLit && kbOpen == g_lastBorderKbOpen)
        return;
    g_lastBorderGameX = gameX;
    g_lastBorderLit = menuLit;
    g_lastBorderKbOpen = kbOpen;
    hardrpg::KeyboardRect r;
    if (!hardrpg::GameKeyboard::menuRect(gameX, r)) {
        g_borderIconsTex.hide();
        return;
    }
    hardrpg::Image img;
    hardrpg::drawGameButtons(img, gameX, kbOpen, menuLit);
    g_borderIconsTex.set(img, 0, 0);
}

void applyPowerSaving(bool powerSaving, bool fromMenu) {
    hardrpg::applyClocks(powerSaving);
    if (fromMenu)
        vitaPowerLogNote(powerSaving ? "CPU speed changed in game: Power saving" : "CPU speed changed in game: Full speed");
}

void startPowerLog(const std::string &engine, const std::string &game, bool powerSaving) {
    vitaPowerLogStart(engine.c_str(), game, powerSaving);
}

void countPowerLogFrame() { vitaPowerLogFrame(); }

void updateStatsPanel(int metricsLevel, int gameX, double fps, double frameMs, double jsMs) {
    if (metricsLevel <= 0) {
        g_statsPanelTex.hide();
        return;
    }
    hardrpg::View *view = ensureUiView();
    if (!view) return;

    char head[32];
    std::snprintf(head, sizeof head, "%.0f FPS", fps);
    const int tone = fps >= 55.0 ? 1 : fps >= 30.0 ? 2 : 3;
    std::vector<hardrpg::View::StatRow> rows;
    if (metricsLevel >= 2) {
        char msBuf[48];
        std::snprintf(msBuf, sizeof msBuf, "%.1f / %.1f ms", frameMs, jsMs);
        rows.push_back({"", msBuf, 0});
    }
    // Full stats: the same rows as the RGSS overlay (CPU load and clock,
    // GPU and video memory, memory, battery with temperature, power drawn).
    if (metricsLevel >= 3) {
        static uint64_t s_lastVramUs = 0;
        const uint64_t nowUs = sceKernelGetProcessTimeWide();
        if (!s_lastVramUs || nowUs - s_lastVramUs >= 1000000ULL) {
            double vramTotal = 0.0, vramUsed = 0.0;
            vita_render_thread::runSync([&] {
                vramTotal = vglMemTotal(VGL_MEM_VRAM) / 1048576.0;
                vramUsed = vramTotal - vglMemFree(VGL_MEM_VRAM) / 1048576.0;
            });
            g_deviceStats.setVram(vramUsed, vramTotal);
            s_lastVramUs = nowUs;
        }
        g_deviceStats.appendDeviceRows(rows);
    }
    const int width = 104;
    const bool inBorder = gameX >= width + 8;
    const hardrpg::Image &panel = view->statsPanel(head, tone, rows, width, !inBorder);
    g_statsPanelTex.set(panel, inBorder ? (gameX - width) / 2 : 8, 544 - panel.height - 8);
}

void hideStatsPanel() { g_statsPanelTex.hide(); }

// ---- Fullscreen auto-hiding draggable vertical [Menu / Keyboard] slice ------
// Matches HardRPG's vertical left-border icon layout (Menu stacked above
// Keyboard) instead of a horizontal bar, and tucks into a slim edge handle.
constexpr int kDockTabW = 16;
constexpr int kDockTabH = 56;
constexpr int kDockSliceX = 8;
constexpr int kDockSliceW = 52;
constexpr int kDockSliceH = 108;
constexpr uint64_t kDockAutoHideUs = 4500000ULL;

GlOverlayTex g_dockTabTex;
GlOverlayTex g_dockSliceTex;
int g_dockY = 16;
int g_dockLastLit = -1; // 0 none, 1 menu, 2 keyboard
bool g_dockExpanded = true;
uint64_t g_dockHideAtUs = 0; // initialized on first tick
bool g_dockCapturing = false;
bool g_dockDragging = false;
int g_dockPressX = 0;
int g_dockPressY = 0;
int g_dockStartY = 16;
bool g_dockWasExpandedOnPress = false;
bool g_borderTouching = false;
bool g_borderMenuTouch = false;
bool g_borderKbTouch = false;

void drawFloatingDockOverlay(const float proj[16]);
void drawKeyboardOverlay(const float proj[16]);

// A plain arrow, white with a black outline, drawn pixel by pixel so every
// edge is a clean straight or 45-degree line. Its tip is pixel (0, 0).
static void buildCursorImage(hardrpg::Image &img) {
    static const char *const kRows[] = {
        "B",
        "BB",
        "BWB",
        "BWWB",
        "BWWWB",
        "BWWWWB",
        "BWWWWWB",
        "BWWWWWWB",
        "BWWWWWWWB",
        "BWWWWWWWWB",
        "BWWWWWWWWWB",
        "BWWWWWWBBBBB",
        "BWWWBWWB",
        "BWWBBWWB",
        "BWB  BWWB",
        "BB   BWWB",
        "B     BWWB",
        "      BWWB",
        "       BB",
    };
    const int W = 12, H = int(sizeof(kRows) / sizeof(kRows[0]));
    img.width = W;
    img.height = H;
    img.rgba.assign(size_t(W) * H * 4, 0);
    for (int y = 0; y < H; ++y)
        for (int x = 0; kRows[y][x]; ++x) {
            const char c = kRows[y][x];
            if (c != 'B' && c != 'W') continue;
            uint8_t *p = &img.rgba[(size_t(y) * W + x) * 4];
            p[0] = p[1] = p[2] = c == 'W' ? 255 : 0;
            p[3] = 255;
        }
    img.touch();
}

// The arrow shows while the pointer moves or a mouse button is held, stays
// 2 s after that, then fades out over half a second and hides until the
// next move or click.
void setPointerCursor(bool shown, int x, int y, bool pressed) {
    static int lastX = -1, lastY = -1;
    static uint64_t activeUs = 0;
    constexpr uint64_t kHoldUs = 2000000, kFadeUs = 500000;
    if (!shown) {
        g_cursorTex.hide();
        lastX = lastY = -1;
        return;
    }
    const uint64_t now = sceKernelGetProcessTimeWide();
    if (x != lastX || y != lastY || pressed || !activeUs) {
        lastX = x;
        lastY = y;
        activeUs = now;
    }
    const uint64_t idle = now - activeUs;
    if (idle >= kHoldUs + kFadeUs) {
        g_cursorTex.hide();
        return;
    }
    if (g_cursorImg.empty()) buildCursorImage(g_cursorImg);
    // The image has a one-pixel outline left and above the tip.
    g_cursorTex.set(g_cursorImg, x, y);
    g_cursorTex.alpha = idle <= kHoldUs ? 1.f : 1.f - float(idle - kHoldUs) / float(kFadeUs);
}

void updateTouchButtons(const GameRect &game) {
    const int mode = g_profile.enabled ? g_profile.front : 0;
    if ((mode != 1 && mode != 3) || game.w <= 0.f || game.h <= 0.f) {
        g_touchButtonTex[0].hide();
        g_touchButtonTex[1].hide();
        return;
    }
    hardrpg::View *view = ensureUiView();
    if (!view) return;
    // The zones ControlState presses (game picture coordinates), as
    // launcher/vita_controls.rb draws them in RGSS games.
    const int bw = int(game.w * 0.25f), bh = int(game.h * 0.2f);
    const int right = int(game.x + game.w) - bw, bottom = int(game.y + game.h) - bh;
    if (mode == 1) {
        g_touchButtonTex[0].set(view->touchButton(hardrpg::tr(hardrpg::controlName(g_profile.frontLeft)), bw, bh),
                                int(game.x), bottom);
    } else {
        const int dw = int(game.w * 0.36f), dh = int(game.h * 0.45f);
        g_touchButtonTex[0].set(view->touchButton(hardrpg::tr("D-pad"), dw, dh), int(game.x),
                                int(game.y + game.h) - dh);
    }
    g_touchButtonTex[1].set(view->touchButton(hardrpg::tr(hardrpg::controlName(g_profile.frontRight)), bw, bh),
                            right, bottom);
}

bool overlayTouchCaptured() {
    return g_dockCapturing || g_borderMenuTouch || g_borderKbTouch;
}

void drawOverlays(const float proj[16], int gameX, bool ffActive) {
    const bool useFloatingDock = (gameX < 64);
    const bool kbVis = g_keyboard.visible();
    if (!g_borderIconsTex.shown && !g_statsPanelTex.shown && !ffActive && !useFloatingDock && !kbVis &&
        !g_cursorTex.shown && !g_touchButtonTex[0].shown)
        return;
    if (!g_uiProg.ensure()) return;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, 960, 544);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                        GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    g_touchButtonTex[0].draw(proj);
    g_touchButtonTex[1].draw(proj);
    if (!useFloatingDock) {
        updateBorderIcons(gameX, g_borderMenuTouch);
        g_borderIconsTex.draw(proj);
    } else {
        drawFloatingDockOverlay(proj);
    }
    g_statsPanelTex.draw(proj);
    if (ffActive) {
        if (g_lastFfGameX != gameX || !g_ffBadgeTex.shown) {
            g_lastFfGameX = gameX;
            hardrpg::Image img;
            hardrpg::drawFastForwardBadge(img, gameX);
            const auto r = hardrpg::GameKeyboard::fastForwardRect(gameX);
            g_ffBadgeTex.set(img, r.x, r.y);
        }
        g_ffBadgeTex.draw(proj);
    }
    if (kbVis) {
        drawKeyboardOverlay(proj);
    }
    g_cursorTex.draw(proj);
}

void releaseOverlays() {
    g_borderIconsTex.release();
    g_cursorTex.release();
    g_touchButtonTex[0].release();
    g_touchButtonTex[1].release();
    g_dockTabTex.release();
    g_dockSliceTex.release();
    g_ffBadgeTex.release();
    g_statsPanelTex.release();
    g_kbPanelTex.release();
    g_kbPreviewTex.release();
    if (!g_overlayDiscs.empty()) {
        vita_render_thread::runSync([&] {
            for (auto &kv : g_overlayDiscs)
                if (kv.second) glDeleteTextures(1, &kv.second);
        });
        g_overlayDiscs.clear();
    }
    g_uiView.reset();
    g_lastBorderGameX = -1;
    g_lastBorderKbOpen = false;
    g_lastFfGameX = -1;
    g_dockLastLit = -1;
}

void setPremulPx(hardrpg::Image &img, int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (x < 0 || y < 0 || x >= img.width || y >= img.height || a == 0) return;
    uint8_t *p = &img.rgba[(y * img.width + x) * 4];
    const float fa = a / 255.f;
    const float pr = r * fa;
    const float pg = g * fa;
    const float pb = b * fa;
    const float inv = 1.f - fa;
    p[0] = uint8_t(std::min(255.f, pr + p[0] * inv + 0.5f));
    p[1] = uint8_t(std::min(255.f, pg + p[1] * inv + 0.5f));
    p[2] = uint8_t(std::min(255.f, pb + p[2] * inv + 0.5f));
    p[3] = uint8_t(std::min(255.f, a + p[3] * inv + 0.5f));
}

void fillRectImg(hardrpg::Image &img, int x0, int y0, int w, int h,
                 uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    for (int y = y0; y < y0 + h; ++y)
        for (int x = x0; x < x0 + w; ++x)
            setPremulPx(img, x, y, r, g, b, a);
}

void fillRoundedImg(hardrpg::Image &img, int x0, int y0, int w, int h, int rad,
                    bool roundLeft, uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                    uint8_t br, uint8_t bg, uint8_t bb, uint8_t ba) {
    for (int dy = 0; dy < h; ++dy) {
        for (int dx = 0; dx < w; ++dx) {
            float dist = 0.f;
            bool inCorner = false;
            float cx = 0.f, cy = 0.f;
            if (roundLeft && dx < rad && dy < rad) { cx = float(rad); cy = float(rad); inCorner = true; }
            else if (dx >= w - rad && dy < rad) { cx = float(w - rad - 1); cy = float(rad); inCorner = true; }
            else if (roundLeft && dx < rad && dy >= h - rad) { cx = float(rad); cy = float(h - rad - 1); inCorner = true; }
            else if (dx >= w - rad && dy >= h - rad) { cx = float(w - rad - 1); cy = float(h - rad - 1); inCorner = true; }

            float cov = 1.f;
            bool border = false;
            if (inCorner) {
                const float vx = dx - cx;
                const float vy = dy - cy;
                dist = std::sqrt(vx * vx + vy * vy);
                cov = std::max(0.f, std::min(1.f, float(rad) + 0.5f - dist));
                border = (dist >= float(rad) - 1.15f && cov > 0.f);
            } else {
                border = (dy == 0 || dy == h - 1 || dx == w - 1 || (roundLeft && dx == 0));
            }
            if (cov <= 0.f) continue;
            setPremulPx(img, x0 + dx, y0 + dy, r, g, b, uint8_t(a * cov + 0.5f));
            if (border && ba > 0)
                setPremulPx(img, x0 + dx, y0 + dy, br, bg, bb, uint8_t(ba * cov + 0.5f));
        }
    }
}

void ensureDockTextures(int lit) {
    if (!g_dockTabTex.id) {
        hardrpg::Image tab;
        tab.width = kDockTabW;
        tab.height = kDockTabH;
        tab.rgba.assign(size_t(tab.width * tab.height * 4), 0);
        tab.id = 0xD0C10001ULL;
        fillRoundedImg(tab, 0, 0, kDockTabW, kDockTabH, 7, false,
                       16, 17, 22, 118, 255, 255, 255, 55);
        // Three subtle vertical grip dots.
        for (int i = -1; i <= 1; ++i) {
            fillRectImg(tab, 6, kDockTabH / 2 + i * 8 - 1, 3, 3, 240, 242, 248, 175);
        }
        g_dockTabTex.set(tab, 0, g_dockY);
    }
    const int effLit = (lit > 0) ? lit : (g_keyboard.visible() ? 2 : 0);
    if (!g_dockSliceTex.id || g_dockLastLit != effLit) {
        g_dockLastLit = effLit;
        hardrpg::Image slice;
        slice.width = kDockSliceW;
        slice.height = kDockSliceH;
        slice.rgba.assign(size_t(slice.width * slice.height * 4), 0);
        slice.id = 0xD0C30001ULL + uint64_t(effLit);
        fillRoundedImg(slice, 0, 0, kDockSliceW, kDockSliceH, 12, true,
                       14, 15, 20, 224, 255, 255, 255, 52);
        if (effLit == 1) {
            fillRoundedImg(slice, 4, 4, kDockSliceW - 8, kDockSliceH / 2 - 6, 8, true,
                           218, 42, 62, 210, 0, 0, 0, 0);
        } else if (effLit == 2) {
            fillRoundedImg(slice, 4, kDockSliceH / 2 + 2, kDockSliceW - 8, kDockSliceH / 2 - 6, 8, true,
                           218, 42, 62, 210, 0, 0, 0, 0);
        }
        // Subtle horizontal center divider separating Menu (top) and Keyboard (bottom).
        fillRectImg(slice, 10, kDockSliceH / 2, kDockSliceW - 20, 1, 255, 255, 255, 36);
        // Top half: crisp Hamburger Menu icon (3 bars), matching HardRPG left border.
        fillRectImg(slice, 16, 19, 20, 2, 242, 244, 248, 240);
        fillRectImg(slice, 16, 26, 20, 2, 242, 244, 248, 240);
        fillRectImg(slice, 16, 33, 20, 2, 242, 244, 248, 240);
        // Bottom half: crisp Keyboard icon (frame + keys + spacebar).
        fillRectImg(slice, 13, 72, 26, 2, 242, 244, 248, 240);
        fillRectImg(slice, 13, 88, 26, 2, 242, 244, 248, 240);
        fillRectImg(slice, 13, 72, 2, 18, 242, 244, 248, 240);
        fillRectImg(slice, 37, 72, 2, 18, 242, 244, 248, 240);
        for (int k = 0; k < 5; ++k) {
            fillRectImg(slice, 17 + k * 4, 76, 2, 2, 242, 244, 248, 225);
            fillRectImg(slice, 17 + k * 4, 80, 2, 2, 242, 244, 248, 225);
        }
        fillRectImg(slice, 20, 84, 12, 2, 242, 244, 248, 235);
        g_dockSliceTex.set(slice, kDockSliceX, g_dockY);
    }
    g_dockTabTex.x = 0;
    g_dockTabTex.y = g_dockY;
    g_dockSliceTex.x = kDockSliceX;
    g_dockSliceTex.y = g_dockY;
}

void drawFloatingDockOverlay(const float proj[16]) {
    const uint64_t nowUs = sceKernelGetProcessTimeWide();
    if (g_dockHideAtUs == 0)
        g_dockHideAtUs = nowUs + kDockAutoHideUs;
    if (g_keyboard.visible()) {
        // Keep the vertical slice visible while keyboard is open so the user
        // can tap Keyboard to dismiss or Menu to open settings.
        g_dockExpanded = true;
        g_dockHideAtUs = nowUs + kDockAutoHideUs;
    } else if (g_dockExpanded && !g_dockCapturing && nowUs >= g_dockHideAtUs) {
        g_dockExpanded = false;
    }
    ensureDockTextures(g_dockCapturing ? g_dockLastLit : 0);
    if (g_dockExpanded)
        g_dockSliceTex.draw(proj);
    else
        g_dockTabTex.draw(proj);
}

void drawKeyboardOverlay(const float proj[16]) {
    hardrpg::View *view = ensureUiView();
    if (!view) return;
    const auto &layout = g_keyboard.layout();
    const uint64_t nowMs = sceKernelGetProcessTimeWide() / 1000;

    // Frosted dark glass backing behind each keyboard panel.
    for (const auto &p : layout.panels) {
        drawOverlayRounded(proj, float(p.x), float(p.y), float(p.w), float(p.h),
                           16.f, 12, 14, 20, 0.72f);
    }

    const hardrpg::Image &panel = view->keyboardPanel(g_keyboard);
    g_kbPanelTex.set(panel, 8, hardrpg::GameKeyboard::top);
    g_kbPanelTex.draw(proj);

    const int lit = g_keyboard.litIndex();
    const float glow = g_keyboard.litAlpha(nowMs);
    if (lit >= 0 && glow > 0.f && lit < static_cast<int>(layout.keys.size())) {
        const auto &r = layout.keys[lit].rect;
        drawOverlayRounded(proj, float(r.x), float(r.y), float(r.w), float(r.h),
                           8.f, 255, 255, 255, 0.22f * glow);
    }
    if (g_keyboard.controlledByPad() && g_keyboard.focusIndex() != lit &&
        g_keyboard.focusIndex() >= 0 &&
        g_keyboard.focusIndex() < static_cast<int>(layout.keys.size())) {
        const auto &r = layout.keys[g_keyboard.focusIndex()].rect;
        drawOverlayRounded(proj, float(r.x), float(r.y), float(r.w), float(r.h),
                           8.f, 255, 255, 255, 0.18f);
    }
    if (g_keyboard.previewing() && lit >= 0 && lit < static_cast<int>(layout.keys.size())) {
        const auto &k = layout.keys[lit];
        const auto pr = hardrpg::GameKeyboard::previewRect(k.rect);
        drawOverlayRounded(proj, float(pr.x), float(pr.y), float(pr.w), float(pr.h),
                           12.f, 16, 18, 26, 0.86f);
        const hardrpg::Image &prev = view->keyPreview(g_keyboard.keyText(k), pr.w, pr.h);
        g_kbPreviewTex.set(prev, pr.x, pr.y);
        g_kbPreviewTex.draw(proj);
    }
}

bool menuIconTouched(int gameX, int x, int y) {
    return hardrpg::GameKeyboard::menuTouched(gameX, x, y);
}

void collapseFloatingDock() {
    g_dockExpanded = false;
    g_dockCapturing = false;
    g_dockDragging = false;
    g_dockLastLit = 0;
}

OverlayAction handleOverlayTouch(int gameX, bool touching, int x, int y, uint64_t nowUs) {
    if (gameX >= 64) {
        if (touching && !g_borderTouching) {
            g_borderMenuTouch = menuIconTouched(gameX, x, y);
            g_borderKbTouch = !g_borderMenuTouch && keyboardIconTouched(gameX, x, y);
            if (g_borderMenuTouch) updateBorderIcons(gameX, true);
        } else if (!touching && g_borderTouching) {
            OverlayAction act = OverlayAction::None;
            if (g_borderMenuTouch) {
                updateBorderIcons(gameX, false);
                act = OverlayAction::OpenMenu;
            } else if (g_borderKbTouch) {
                act = OverlayAction::OpenKeyboard;
            }
            g_borderMenuTouch = false;
            g_borderKbTouch = false;
            g_borderTouching = false;
            return act;
        }
        g_borderTouching = touching;
        return OverlayAction::None;
    }

    // Fullscreen (16:9 / stretched) floating vertical edge handle & slice.
    if (g_dockHideAtUs == 0)
        g_dockHideAtUs = nowUs + kDockAutoHideUs;
    if (g_dockExpanded && !g_dockCapturing && !g_keyboard.visible() && nowUs >= g_dockHideAtUs)
        g_dockExpanded = false;

    if (touching && !g_borderTouching) {
        bool hit = false;
        if (g_dockExpanded) {
            hit = (x >= 0 && x <= kDockSliceX + kDockSliceW + 12 &&
                   y >= g_dockY - 8 && y <= g_dockY + kDockSliceH + 8);
            if (!hit && !g_keyboard.visible()) {
                // Tapping outside the expanded slice tucks it away immediately.
                g_dockExpanded = false;
                g_dockLastLit = 0;
            }
        } else {
            hit = (x >= 0 && x <= 38 &&
                   y >= g_dockY - 12 && y <= g_dockY + kDockTabH + 12);
        }
        if (hit) {
            g_dockCapturing = true;
            g_dockDragging = false;
            g_dockPressX = x;
            g_dockPressY = y;
            g_dockStartY = g_dockY;
            g_dockWasExpandedOnPress = g_dockExpanded;
            g_dockHideAtUs = nowUs + kDockAutoHideUs;
            if (g_dockExpanded) {
                const int lit = (y < g_dockY + kDockSliceH / 2) ? 1 : 2;
                ensureDockTextures(lit);
            }
        }
    } else if (touching && g_dockCapturing) {
        const int dy = y - g_dockPressY;
        if (!g_dockDragging && std::abs(dy) > 14) {
            g_dockDragging = true;
            g_dockExpanded = true;
            ensureDockTextures(0);
        }
        if (g_dockDragging) {
            g_dockY = std::max(12, std::min(544 - kDockSliceH - 12, g_dockStartY + dy));
            g_dockHideAtUs = nowUs + kDockAutoHideUs;
        }
    } else if (!touching && g_borderTouching && g_dockCapturing) {
        const bool wasDrag = g_dockDragging;
        const bool wasExp = g_dockWasExpandedOnPress;
        const int py = g_dockPressY;
        g_dockCapturing = false;
        g_dockDragging = false;
        ensureDockTextures(0);
        g_borderTouching = false;
        if (wasDrag) {
            g_dockHideAtUs = nowUs + kDockAutoHideUs;
            return OverlayAction::None;
        }
        if (!wasExp) {
            g_dockExpanded = true;
            g_dockHideAtUs = nowUs + kDockAutoHideUs;
            return OverlayAction::None;
        }
        g_dockExpanded = false;
        return (py < g_dockY + kDockSliceH / 2) ? OverlayAction::OpenMenu
                                                : OverlayAction::OpenKeyboard;
    }

    g_borderTouching = touching;
    return OverlayAction::None;
}

bool keyboardIconTouched(int gameX, int x, int y) {
    return hardrpg::GameKeyboard::iconTouched(gameX, x, y);
}

void toggleKeyboard(int gameX) {
    g_keyboard.setGameOffset(gameX);
    if (g_keyboard.visible()) {
        g_keyboard.close();
    } else {
        g_keyboard.open(false);
        // Ensure dock sits above the keyboard area in fullscreen mode so both
        // Menu and Keyboard buttons remain reachable while typing.
        if (gameX < 64 && g_dockY + kDockSliceH > hardrpg::GameKeyboard::top - 8)
            g_dockY = 16;
    }
    g_kbPrevTouch = false;
}

void closeKeyboard() {
    if (g_keyboard.visible())
        g_keyboard.close();
    g_kbPrevTouch = false;
}

bool keyboardVisible() { return g_keyboard.visible(); }
bool keyboardCapturing() { return g_keyboard.capturing(); }

KeyboardStep stepKeyboard(const SceCtrlData &pad, int gameX) {
    KeyboardStep out;
    g_keyboard.setGameOffset(gameX);
    hardrpg::ControlSample sample = sampleFrom(pad, /*front=*/true, /*rear=*/false);
    const bool tDown = !sample.front.empty();
    if (g_keyboard.visible() && tDown && !g_kbPrevTouch && gameX < 64) {
        const int tx = int(sample.front[0].x * 960.f);
        const int ty = int(sample.front[0].y * 544.f);
        if (tx >= 0 && tx <= kDockSliceX + kDockSliceW + 12 &&
            ty >= g_dockY - 8 && ty <= g_dockY + kDockSliceH + 8) {
            g_kbPrevTouch = tDown;
            if (ty < g_dockY + kDockSliceH / 2) {
                g_keyboard.close();
                out.menuWanted = true;
            } else {
                g_keyboard.close();
            }
            out.capturing = g_keyboard.capturing();
            if (!out.capturing) {
                g_borderTouching = true;
                g_borderMenuTouch = false;
                g_borderKbTouch = false;
                g_dockCapturing = false;
                g_dockDragging = false;
            }
            return out;
        }
    }
    g_kbPrevTouch = tDown;

    g_keyboard.circleConfirms = hardrpg::confirmIsCircle();
    out.typedChar = g_keyboard.step(sample);
    out.menuWanted = g_keyboard.takeMenuRequest();
    out.capturing = g_keyboard.capturing();
    if (!out.capturing) {
        g_borderTouching = tDown;
        g_borderMenuTouch = false;
        g_borderKbTouch = false;
        g_dockCapturing = false;
        g_dockDragging = false;
    }

    const auto held = g_keyboard.heldKeys();
    for (size_t sc = 0; sc < held.size(); ++sc) {
        if (!held[sc]) continue;
        const int dom = usbScancodeToDomKeyCode(static_cast<int>(sc));
        if (dom > 0 &&
            std::find(out.keyCodes.begin(), out.keyCodes.end(), dom) == out.keyCodes.end()) {
            out.keyCodes.push_back(dom);
        }
    }
    return out;
}

bool runModalMenu(
    const std::string &gameKey,
    const float proj[16],
    const std::function<void()> &repaintGame,
    const std::function<bool(const char *cmd, int row, std::string &reply)> &cheatCb,
    const std::function<void(const Settings &)> &onSettingsChanged) {
    if (gameKey.size() != 16) return false;
    hardrpg::GameMenu menu;
    menu.cheat = cheatCb;
    menu.rescueNote = vita_rescue::pausedNote();
    menu.saveStates = true;
    const std::string cfgPath = "ux0:/data/hardrpg/config/" + gameKey + ".json";
    if (!menu.open(cfgPath, /*gpu=*/true)) {
        vita_log("[menu] GameMenu::open failed (active game mismatch or missing font)\n");
        return false;
    }

    MenuQuadPainter painter;
    hardrpg::GameMenu::Exit exitState = hardrpg::GameMenu::Staying;
    while (exitState == hardrpg::GameMenu::Staying) {
        menu.step();
        if (menu.takeChanged()) {
            const Settings st = parseSettingsJson(menu.valuesJson());
            loadControlProfile(gameKey);
            if (onSettingsChanged) onSettingsChanged(st);
        }
        exitState = menu.exit();
        if (exitState != hardrpg::GameMenu::Staying)
            break;
        const hardrpg::View *view = menu.frame();
        if (repaintGame) repaintGame();
        // GL only on Core 1 (the render thread owns the vitaGL context).
        vita_render_thread::runSync([&] {
            if (view) painter.draw(proj, *view);
            vglSwapBuffers(GL_FALSE);
        });
        sceDisplayWaitVblankStart();
    }

    menu.close();
    vita_render_thread::runSync([&] { painter.release(); });
    return exitState == hardrpg::GameMenu::BackToLibrary;
}

} // namespace vita_menu

#endif // HARDRPG_IN_GAME_MENU
