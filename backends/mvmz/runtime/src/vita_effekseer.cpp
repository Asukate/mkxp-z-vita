#include "vita_effekseer.h"
#include "vita_render_thread.h"

#if defined(VITA) && defined(HARDRPG_EFFEKSEER)

#include "dom_shim.h"
#include "host_iface.h"
#include "vita_canvas_backend.h"
#include "vita_shader_binary.h"

#include <Effekseer.h>
#include <vitaGL.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace vita_effekseer {
namespace {

extern "C" void vita_log(const char *msg);
static void efkLog(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vita_log(buf);
}

static std::string u16ToUtf8(const char16_t *src) {
    if (!src) return {};
    std::string out;
    for (size_t i = 0; src[i] != 0; ++i) {
        uint32_t cp = (uint32_t)src[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && src[i + 1] >= 0xDC00 && src[i + 1] <= 0xDFFF) {
            cp = 0x10000 + (((cp - 0xD800) << 10) | ((uint32_t)src[i + 1] - 0xDC00));
            ++i;
        }
        if (cp < 0x80) {
            out.push_back((char)cp);
        } else if (cp < 0x800) {
            out.push_back((char)(0xC0 | (cp >> 6)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back((char)(0xE0 | (cp >> 12)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else {
            out.push_back((char)(0xF0 | (cp >> 18)));
            out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        }
    }
    for (char &ch : out) if (ch == '\\') ch = '/';
    // Collapse "a/../b" segments produced by Effekseer relative texture paths.
    std::vector<std::string> parts;
    size_t pos = 0;
    while (pos <= out.size()) {
        size_t slash = out.find('/', pos);
        if (slash == std::string::npos) slash = out.size();
        std::string seg = out.substr(pos, slash - pos);
        if (seg == "..") {
            if (!parts.empty() && parts.back() != "..") parts.pop_back();
        } else if (!seg.empty() && seg != ".") {
            parts.push_back(seg);
        }
        if (slash == out.size()) break;
        pos = slash + 1;
    }
    std::string norm;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) norm.push_back('/');
        norm += parts[i];
    }
    return norm;
}

static std::u16string utf8ToU16(const char *src) {
    if (!src) return {};
    std::u16string out;
    const uint8_t *s = reinterpret_cast<const uint8_t *>(src);
    for (size_t i = 0; s[i];) {
        uint32_t cp = s[i];
        if (cp < 0x80) {
            ++i;
        } else if ((cp & 0xE0) == 0xC0 && s[i + 1]) {
            cp = ((cp & 0x1F) << 6) | (s[i + 1] & 0x3F);
            i += 2;
        } else if ((cp & 0xF0) == 0xE0 && s[i + 1] && s[i + 2]) {
            cp = ((cp & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F);
            i += 3;
        } else if ((cp & 0xF8) == 0xF0 && s[i + 1] && s[i + 2] && s[i + 3]) {
            cp = ((cp & 0x07) << 18) | ((s[i + 1] & 0x3F) << 12) |
                 ((s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F);
            i += 4;
        } else {
            ++i;
            continue;
        }
        if (cp <= 0xFFFF) {
            out.push_back((char16_t)cp);
        } else {
            cp -= 0x10000;
            out.push_back((char16_t)(0xD800 | (cp >> 10)));
            out.push_back((char16_t)(0xDC00 | (cp & 0x3FF)));
        }
    }
    return out;
}

static inline bool isPow2(int v) { return v > 0 && (v & (v - 1)) == 0; }

// ---- FileInterface --------------------------------------------------------

class MemFileReader final : public Effekseer::FileReader {
public:
    explicit MemFileReader(host::FileData *fd) : fd_(fd) {}
    ~MemFileReader() override { if (fd_) host::freeFile(fd_); }
    size_t Read(void *buffer, size_t size) override {
        if (!fd_ || pos_ >= fd_->size) return 0;
        const size_t avail = fd_->size - pos_;
        const size_t n = size < avail ? size : avail;
        std::memcpy(buffer, fd_->data + pos_, n);
        pos_ += n;
        return n;
    }
    void Seek(int position) override {
        if (!fd_) return;
        if (position < 0) pos_ = 0;
        else if ((size_t)position > fd_->size) pos_ = fd_->size;
        else pos_ = (size_t)position;
    }
    int GetPosition() const override { return (int)pos_; }
    size_t GetLength() const override { return fd_ ? fd_->size : 0; }

private:
    host::FileData *fd_ = nullptr;
    size_t pos_ = 0;
};

class VitaFileInterface final : public Effekseer::FileInterface {
public:
    Effekseer::FileReaderRef OpenRead(const char16_t *path) override {
        const std::string p = u16ToUtf8(path);
        host::FileData *fd = host::readFile(p);
        if (!fd) {
            // Try fallback under effects/ if relative path omitted prefix.
            if (p.rfind("effects/", 0) != 0) fd = host::readFile("effects/" + p);
        }
        if (!fd) return nullptr;
        return Effekseer::MakeRefPtr<MemFileReader>(fd);
    }
    Effekseer::FileWriterRef OpenWrite(const char16_t *) override { return nullptr; }
};

// ---- Backend Texture & Loaders --------------------------------------------

class VitaEfkTexture final : public Effekseer::Backend::Texture {
public:
    GLuint glTex = 0;
    bool pot = false;
    VitaEfkTexture(GLuint t, int w, int h) : glTex(t), pot(isPow2(w) && isPow2(h)) {
        param_.Size = {w, h, 1};
        param_.Format = Effekseer::Backend::TextureFormatType::R8G8B8A8_UNORM;
        param_.Dimension = 2;
        param_.MipLevelCount = 1;
    }
    ~VitaEfkTexture() override {
        if (glTex) glDeleteTextures(1, &glTex);
    }
};

class VitaTextureLoader final : public Effekseer::TextureLoader {
public:
    Effekseer::TextureRef Load(const char16_t *path, Effekseer::TextureType) override {
        const std::string p = u16ToUtf8(path);
        auto it = cache_.find(p);
        if (it != cache_.end()) return it->second;

        host::FileData *fd = host::readFile(p);
        if (!fd && p.rfind("effects/", 0) != 0) fd = host::readFile("effects/" + p);
        if (!fd) {
            efkLog("[effekseer] missing texture: %s\n", p.c_str());
            return nullptr;
        }
        Effekseer::TextureRef ref = Load(fd->data, (int32_t)fd->size,
                                         Effekseer::TextureType::Color, false);
        host::freeFile(fd);
        if (ref.Get() != nullptr) cache_[p] = ref;
        return ref;
    }

    Effekseer::TextureRef Load(const void *data, int32_t size,
                               Effekseer::TextureType, bool) override {
        if (!data || size <= 0) return nullptr;
        int w = 0, h = 0;
        uint8_t *pixels = nullptr;
        if (host::decodeImage(static_cast<const uint8_t *>(data), (size_t)size,
                              &w, &h, &pixels) <= 0 || !pixels) {
            return nullptr;
        }
        GLuint tex = 0;
        glGenTextures(1, &tex);
        if (!tex) { host::freeImage(pixels); return nullptr; }
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        host::freeImage(pixels);
        if (glGetError() != GL_NO_ERROR) {
            glDeleteTextures(1, &tex);
            return nullptr;
        }
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        auto backend = Effekseer::MakeRefPtr<VitaEfkTexture>(tex, w, h);
        auto out = Effekseer::MakeRefPtr<Effekseer::Texture>();
        out->SetBackend(backend);
        return out;
    }

    void Unload(Effekseer::TextureRef) override {}
    void ClearCache() { cache_.clear(); }

private:
    std::unordered_map<std::string, Effekseer::TextureRef> cache_;
};

class VitaModelLoader final : public Effekseer::ModelLoader {
public:
    Effekseer::ModelRef Load(const char16_t *path) override {
        const std::string p = u16ToUtf8(path);
        auto it = cache_.find(p);
        if (it != cache_.end()) return it->second;
        host::FileData *fd = host::readFile(p);
        if (!fd && p.rfind("effects/", 0) != 0) fd = host::readFile("effects/" + p);
        if (!fd) {
            efkLog("[effekseer] missing model: %s\n", p.c_str());
            return nullptr;
        }
        auto model = Effekseer::MakeRefPtr<Effekseer::Model>(fd->data, (int32_t)fd->size);
        host::freeFile(fd);
        cache_[p] = model;
        return model;
    }
    Effekseer::ModelRef Load(const void *data, int32_t size) override {
        if (!data || size <= 0) return nullptr;
        return Effekseer::MakeRefPtr<Effekseer::Model>(data, size);
    }
    void Unload(Effekseer::ModelRef) override {}
    void ClearCache() { cache_.clear(); }

private:
    std::unordered_map<std::string, Effekseer::ModelRef> cache_;
};

// ---- Shared Batched VitaGL Particle Pipeline ------------------------------

struct EfkVert {
    float x, y, z;
    float r, g, b, a;
    float u, v;
};

struct EfkProgram {
    GLuint handle = 0;
    GLint wvp = -1;
    GLint pos = -1;
    GLint col = -1;
    GLint uv = -1;
    GLint tex = -1;
    GLint emissive = -1;
};

struct EfkState {
    bool initialized = false;
    bool available = false;
    EfkProgram prog;
    GLuint whiteTex = 0;

    Effekseer::ManagerRef manager;
    Effekseer::RefPtr<VitaFileInterface> fileIface;
    Effekseer::RefPtr<VitaTextureLoader> texLoader;
    Effekseer::RefPtr<VitaModelLoader> modelLoader;

    float proj[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    float cam[16]  = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,-10,1};
    float vpRowMajor[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    float camRight[3] = {1, 0, 0};
    float camUp[3]    = {0, 1, 0};
    float camFront[3] = {0, 0, -1};

    // Active batch state during drawHandle
    std::vector<EfkVert> verts;
    GLuint curTex = 0;
    bool curPot = false;
    Effekseer::AlphaBlendType curBlend = Effekseer::AlphaBlendType::Blend;
    Effekseer::TextureWrapType curWrap = Effekseer::TextureWrapType::Clamp;
    float curEmissive = 1.0f;
    bool stateBound = false;
    uint32_t frameVerts = 0;
    static constexpr uint32_t kMaxVertsPerDraw = 480;   // multiple of 3, < vitaGL 512 cap
    static constexpr uint32_t kMaxVertsPerCall = 18000; // perf safety cap

    int nextEffectId = 1;
    std::unordered_map<int, Effekseer::EffectRef> effects;
};

static EfkState g_efk;

static void recomputeVP() {
    // Column-major C = proj * cam, then transposed to row-major for Cg mul(wvp, v).
    float colMaj[16];
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k)
                sum += g_efk.proj[k * 4 + row] * g_efk.cam[col * 4 + k];
            colMaj[col * 4 + row] = sum;
        }
    }
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col)
            g_efk.vpRowMajor[row * 4 + col] = colMaj[col * 4 + row];

    // Extract camera basis vectors from view matrix (rows of upper-left 3x3).
    g_efk.camRight[0] = g_efk.cam[0]; g_efk.camRight[1] = g_efk.cam[4]; g_efk.camRight[2] = g_efk.cam[8];
    g_efk.camUp[0]    = g_efk.cam[1]; g_efk.camUp[1]    = g_efk.cam[5]; g_efk.camUp[2]    = g_efk.cam[9];
    g_efk.camFront[0] = g_efk.cam[2]; g_efk.camFront[1] = g_efk.cam[6]; g_efk.camFront[2] = g_efk.cam[10];
}

static void applyEfkBlend(Effekseer::AlphaBlendType blend) {
    switch (blend) {
    case Effekseer::AlphaBlendType::Opacity:
        glDisable(GL_BLEND);
        break;
    case Effekseer::AlphaBlendType::Add:
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
        break;
    case Effekseer::AlphaBlendType::Sub:
        glEnable(GL_BLEND);
        glBlendEquationSeparate(GL_FUNC_REVERSE_SUBTRACT, GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
        break;
    case Effekseer::AlphaBlendType::Mul:
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_ZERO, GL_SRC_COLOR, GL_ZERO, GL_ONE);
        break;
    case Effekseer::AlphaBlendType::Blend:
    default:
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        break;
    }
}

static void flushBatch() {
    if (g_efk.verts.empty()) return;
    const EfkProgram &p = g_efk.prog;
    glUseProgram(p.handle);
    glUniformMatrix4fv(p.wvp, 1, GL_FALSE, g_efk.vpRowMajor);
    if (p.emissive >= 0) glUniform1f(p.emissive, g_efk.curEmissive);
    applyEfkBlend(g_efk.curBlend);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_efk.curTex ? g_efk.curTex : g_efk.whiteTex);
    const GLint wrap = (g_efk.curWrap == Effekseer::TextureWrapType::Repeat && g_efk.curPot)
        ? GL_REPEAT : GL_CLAMP_TO_EDGE;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    glEnableVertexAttribArray(p.pos);
    glEnableVertexAttribArray(p.col);
    glEnableVertexAttribArray(p.uv);

    const size_t total = g_efk.verts.size();
    size_t done = 0;
    while (done < total) {
        size_t chunk = total - done;
        if (chunk > EfkState::kMaxVertsPerDraw) chunk = EfkState::kMaxVertsPerDraw;
        chunk -= chunk % 3;
        if (chunk == 0) break;
        const float *base = &g_efk.verts[done].x;
        glVertexAttribPointer(p.pos, 3, GL_FLOAT, GL_FALSE, sizeof(EfkVert), base);
        glVertexAttribPointer(p.col, 4, GL_FLOAT, GL_FALSE, sizeof(EfkVert), base + 3);
        glVertexAttribPointer(p.uv,  2, GL_FLOAT, GL_FALSE, sizeof(EfkVert), base + 7);
        glDrawArrays(GL_TRIANGLES, 0, (GLsizei)chunk);
        done += chunk;
    }
    g_efk.verts.clear();
}

static void setMaterialState(Effekseer::Effect *effect,
                             const Effekseer::NodeRendererBasicParameter *basic) {
    GLuint tex = g_efk.whiteTex;
    bool pot = true;
    Effekseer::AlphaBlendType blend = Effekseer::AlphaBlendType::Blend;
    Effekseer::TextureWrapType wrap = Effekseer::TextureWrapType::Clamp;
    float emissive = 1.0f;

    if (basic) {
        blend = basic->AlphaBlend;
        wrap = basic->TextureWraps[0];
        emissive = basic->EmissiveScaling > 0.0f ? basic->EmissiveScaling : 1.0f;
        const int32_t idx = basic->TextureIndexes[0];
        if (effect && idx >= 0) {
            auto tRef = effect->GetColorImage(idx);
            if (tRef.Get() != nullptr && tRef->GetBackend().Get() != nullptr) {
                auto *vt = static_cast<VitaEfkTexture *>(tRef->GetBackend().Get());
                if (vt && vt->glTex) { tex = vt->glTex; pot = vt->pot; }
            }
        }
    }

    if (!g_efk.stateBound || tex != g_efk.curTex || blend != g_efk.curBlend ||
        wrap != g_efk.curWrap || std::fabs(emissive - g_efk.curEmissive) > 1e-4f) {
        flushBatch();
        g_efk.curTex = tex;
        g_efk.curPot = pot;
        g_efk.curBlend = blend;
        g_efk.curWrap = wrap;
        g_efk.curEmissive = emissive;
        g_efk.stateBound = true;
    }
}

static inline void emitTri(const EfkVert &a, const EfkVert &b, const EfkVert &c) {
    if (g_efk.frameVerts + 3 > EfkState::kMaxVertsPerCall) return;
    g_efk.verts.push_back(a);
    g_efk.verts.push_back(b);
    g_efk.verts.push_back(c);
    g_efk.frameVerts += 3;
    if (g_efk.verts.size() >= EfkState::kMaxVertsPerDraw) flushBatch();
}

static inline void emitQuad(const EfkVert &v0, const EfkVert &v1,
                            const EfkVert &v2, const EfkVert &v3) {
    emitTri(v0, v1, v2);
    emitTri(v2, v1, v3);
}

static inline void mulColor(const Effekseer::Color &a, const Effekseer::Color &b,
                            float &r, float &g, float &bl, float &al) {
    constexpr float inv = 1.0f / (255.0f * 255.0f);
    r  = (float)a.R * (float)b.R * inv;
    g  = (float)a.G * (float)b.G * inv;
    bl = (float)a.B * (float)b.B * inv;
    al = (float)a.A * (float)b.A * inv;
}

static inline void transformMat43(const Effekseer::SIMD::Mat43f &m,
                                  float lx, float ly, float lz,
                                  float &ox, float &oy, float &oz) {
    Effekseer::SIMD::Vec3f v = Effekseer::SIMD::Vec3f::Transform(
        Effekseer::SIMD::Vec3f(lx, ly, lz), m);
    ox = v.GetX(); oy = v.GetY(); oz = v.GetZ();
}

// Compute a billboarded basis for Sprite / Ring when Billboard != Fixed.
static void computeBillboardPos(const Effekseer::SIMD::Mat43f &srt,
                                Effekseer::BillboardType bb,
                                float lx, float ly,
                                float &ox, float &oy, float &oz) {
    if (bb == Effekseer::BillboardType::Fixed) {
        transformMat43(srt, lx, ly, 0.0f, ox, oy, oz);
        return;
    }
    const Effekseer::SIMD::Vec3f tr = srt.GetTranslation();
    const Effekseer::SIMD::Vec3f sc = srt.GetScale();
    const float sx = lx * sc.GetX();
    const float sy = ly * sc.GetY();
    if (bb == Effekseer::BillboardType::YAxisFixed) {
        const float rx = g_efk.camRight[0], rz = g_efk.camRight[2];
        const float rl = std::sqrt(rx * rx + rz * rz);
        const float nx = rl > 1e-5f ? rx / rl : 1.0f;
        const float nz = rl > 1e-5f ? rz / rl : 0.0f;
        ox = tr.GetX() + nx * sx;
        oy = tr.GetY() + sy;
        oz = tr.GetZ() + nz * sx;
        return;
    }
    if (bb == Effekseer::BillboardType::RotatedBillboard) {
        // Extract Z rotation angle from SRT basis.
        const Effekseer::SIMD::Vec3f bx = Effekseer::SIMD::Vec3f::Transform(
            Effekseer::SIMD::Vec3f(1, 0, 0), srt) - tr;
        const float ang = std::atan2(bx.GetY(), bx.GetX());
        const float cs = std::cos(ang), sn = std::sin(ang);
        const float rx = sx * cs - sy * sn;
        const float ry = sx * sn + sy * cs;
        ox = tr.GetX() + g_efk.camRight[0] * rx + g_efk.camUp[0] * ry;
        oy = tr.GetY() + g_efk.camRight[1] * rx + g_efk.camUp[1] * ry;
        oz = tr.GetZ() + g_efk.camRight[2] * rx + g_efk.camUp[2] * ry;
        return;
    }
    // Standard Billboard / DirectionalBillboard
    ox = tr.GetX() + g_efk.camRight[0] * sx + g_efk.camUp[0] * sy;
    oy = tr.GetY() + g_efk.camRight[1] * sx + g_efk.camUp[1] * sy;
    oz = tr.GetZ() + g_efk.camRight[2] * sx + g_efk.camUp[2] * sy;
}

// ---- 5 Primitive Renderers ------------------------------------------------

class VitaSpriteRenderer final : public Effekseer::SpriteRenderer {
public:
    void BeginRendering(const NodeParameter &param, int32_t, void *) override {
        setMaterialState(param.EffectPointer, param.BasicParameterPtr);
    }
    void Rendering(const NodeParameter &param, const InstanceParameter &inst, void *) override {
        EfkVert q[4];
        const float u0 = inst.UV.X, u1 = inst.UV.X + inst.UV.Width;
        const float v0 = inst.UV.Y, v1 = inst.UV.Y + inst.UV.Height;
        // Positions[0..3]: Lower-left, Lower-right, Upper-left, Upper-right
        const float us[4] = {u0, u1, u0, u1};
        const float vs[4] = {v1, v1, v0, v0};
        for (int i = 0; i < 4; ++i) {
            computeBillboardPos(inst.SRTMatrix43, param.Billboard,
                                inst.Positions[i].GetX(), inst.Positions[i].GetY(),
                                q[i].x, q[i].y, q[i].z);
            mulColor(inst.AllColor, inst.Colors[i], q[i].r, q[i].g, q[i].b, q[i].a);
            q[i].u = us[i];
            q[i].v = vs[i];
        }
        emitQuad(q[0], q[1], q[2], q[3]);
    }
    void EndRendering(const NodeParameter &, void *) override { flushBatch(); }
};

class VitaRingRenderer final : public Effekseer::RingRenderer {
public:
    void BeginRendering(const NodeParameter &param, int32_t, void *) override {
        const auto *basic = param.BasicParameterPtr ? param.BasicParameterPtr : &param.BasicParameter;
        setMaterialState(param.EffectPointer, basic);
    }
    void Rendering(const NodeParameter &param, const InstanceParameter &inst, void *) override {
        const int segs = std::max(3, std::min(32, param.VertexCount));
        const float a0 = inst.ViewingAngleStart * (3.14159265f / 180.0f);
        const float a1 = inst.ViewingAngleEnd   * (3.14159265f / 180.0f);
        const float da = (a1 - a0) / (float)segs;
        const float rOut = inst.OuterLocation.GetX(), yOut = inst.OuterLocation.GetY();
        const float rIn  = inst.InnerLocation.GetX(), yIn  = inst.InnerLocation.GetY();
        const float cr   = std::max(0.0f, std::min(1.0f, inst.CenterRatio));
        const float rMid = rIn + (rOut - rIn) * cr;
        const float yMid = yIn + (yOut - yIn) * cr;

        auto makeV = [&](float ang, float rad, float zOff, const Effekseer::Color &col, float u, float v) {
            EfkVert ev;
            const float lx = std::cos(ang) * rad;
            const float ly = std::sin(ang) * rad;
            if (param.Billboard == Effekseer::BillboardType::Fixed) {
                transformMat43(inst.SRTMatrix43, lx, ly, zOff, ev.x, ev.y, ev.z);
            } else {
                computeBillboardPos(inst.SRTMatrix43, param.Billboard, lx, ly, ev.x, ev.y, ev.z);
            }
            ev.r = col.R / 255.0f; ev.g = col.G / 255.0f;
            ev.b = col.B / 255.0f; ev.a = col.A / 255.0f;
            ev.u = u; ev.v = v;
            return ev;
        };

        const float u0 = inst.UV.X, uw = inst.UV.Width;
        const float v0 = inst.UV.Y, vh = inst.UV.Height;
        const float vMid = v0 + vh * 0.5f;
        const float v1 = v0 + vh;

        for (int i = 0; i < segs; ++i) {
            const float t0 = (float)i / segs, t1 = (float)(i + 1) / segs;
            const float ang0 = a0 + da * i, ang1 = a0 + da * (i + 1);
            const float uu0 = u0 + uw * t0, uu1 = u0 + uw * t1;
            const EfkVert o0 = makeV(ang0, rOut, yOut, inst.OuterColor,  uu0, v0);
            const EfkVert o1 = makeV(ang1, rOut, yOut, inst.OuterColor,  uu1, v0);
            const EfkVert m0 = makeV(ang0, rMid, yMid, inst.CenterColor, uu0, vMid);
            const EfkVert m1 = makeV(ang1, rMid, yMid, inst.CenterColor, uu1, vMid);
            const EfkVert n0 = makeV(ang0, rIn,  yIn,  inst.InnerColor,  uu0, v1);
            const EfkVert n1 = makeV(ang1, rIn,  yIn,  inst.InnerColor,  uu1, v1);
            emitQuad(o0, o1, m0, m1);
            emitQuad(m0, m1, n0, n1);
        }
    }
    void EndRendering(const NodeParameter &, void *) override { flushBatch(); }
};

class VitaRibbonRenderer final : public Effekseer::RibbonRenderer {
public:
    void BeginRendering(const NodeParameter &param, int32_t, void *) override {
        setMaterialState(param.EffectPointer, param.BasicParameterPtr);
    }
    void BeginRenderingGroup(const NodeParameter &, int32_t, void *) override {
        hasPrev_ = false;
    }
    void Rendering(const NodeParameter &, const InstanceParameter &inst, void *) override {
        EfkVert curL, curR;
        transformMat43(inst.SRTMatrix43, inst.Positions[0], 0.0f, 0.0f, curL.x, curL.y, curL.z);
        transformMat43(inst.SRTMatrix43, inst.Positions[1], 0.0f, 0.0f, curR.x, curR.y, curR.z);
        mulColor(inst.AllColor, inst.Colors[0], curL.r, curL.g, curL.b, curL.a);
        mulColor(inst.AllColor, inst.Colors[1], curR.r, curR.g, curR.b, curR.a);
        const float t = inst.InstanceCount > 1
            ? (float)inst.InstanceIndex / (float)(inst.InstanceCount - 1) : 0.0f;
        curL.u = inst.UV.X;
        curR.u = inst.UV.X + inst.UV.Width;
        curL.v = curR.v = inst.UV.Y + inst.UV.Height * t;
        if (hasPrev_) emitQuad(prevL_, prevR_, curL, curR);
        prevL_ = curL;
        prevR_ = curR;
        hasPrev_ = true;
    }
    void EndRendering(const NodeParameter &, void *) override { flushBatch(); }

private:
    bool hasPrev_ = false;
    EfkVert prevL_{}, prevR_{};
};

class VitaTrackRenderer final : public Effekseer::TrackRenderer {
public:
    void BeginRendering(const NodeParameter &param, int32_t, void *) override {
        setMaterialState(param.EffectPointer, param.BasicParameterPtr);
    }
    void BeginRenderingGroup(const NodeParameter &, int32_t, void *) override {
        hasPrev_ = false;
    }
    void Rendering(const NodeParameter &, const InstanceParameter &inst, void *) override {
        const Effekseer::SIMD::Vec3f center = inst.SRTMatrix43.GetTranslation();
        const float halfW = inst.SizeMiddle * 0.5f;
        const float t = inst.InstanceCount > 1
            ? (float)inst.InstanceIndex / (float)(inst.InstanceCount - 1) : 0.0f;
        EfkVert curL, curR;
        curL.x = center.GetX() - g_efk.camRight[0] * halfW;
        curL.y = center.GetY() - g_efk.camRight[1] * halfW;
        curL.z = center.GetZ() - g_efk.camRight[2] * halfW;
        curR.x = center.GetX() + g_efk.camRight[0] * halfW;
        curR.y = center.GetY() + g_efk.camRight[1] * halfW;
        curR.z = center.GetZ() + g_efk.camRight[2] * halfW;
        curL.r = inst.ColorLeftMiddle.R / 255.0f;  curL.g = inst.ColorLeftMiddle.G / 255.0f;
        curL.b = inst.ColorLeftMiddle.B / 255.0f;  curL.a = inst.ColorLeftMiddle.A / 255.0f;
        curR.r = inst.ColorRightMiddle.R / 255.0f; curR.g = inst.ColorRightMiddle.G / 255.0f;
        curR.b = inst.ColorRightMiddle.B / 255.0f; curR.a = inst.ColorRightMiddle.A / 255.0f;
        curL.u = inst.UV.X;
        curR.u = inst.UV.X + inst.UV.Width;
        curL.v = curR.v = inst.UV.Y + inst.UV.Height * t;
        if (hasPrev_) emitQuad(prevL_, prevR_, curL, curR);
        prevL_ = curL;
        prevR_ = curR;
        hasPrev_ = true;
    }
    void EndRendering(const NodeParameter &, void *) override { flushBatch(); }

private:
    bool hasPrev_ = false;
    EfkVert prevL_{}, prevR_{};
};

class VitaModelRenderer final : public Effekseer::ModelRenderer {
public:
    void BeginRendering(const NodeParameter &param, int32_t, void *) override {
        setMaterialState(param.EffectPointer, param.BasicParameterPtr);
    }
    void Rendering(const NodeParameter &param, const InstanceParameter &inst, void *) override {
        if (!param.EffectPointer || param.ModelIndex < 0) return;
        auto model = param.EffectPointer->GetModel(param.ModelIndex);
        if (model.Get() == nullptr) return;
        const int frameCount = model->GetFrameCount();
        if (frameCount <= 0) return;
        const int frame = inst.Time % frameCount;
        const Effekseer::Model::Vertex *verts = model->GetVertexes(frame);
        const Effekseer::Model::Face *faces = model->GetFaces(frame);
        const int faceCount = model->GetFaceCount(frame);
        const int vertCount = model->GetVertexCount(frame);
        if (!verts || !faces || faceCount <= 0) return;

        for (int f = 0; f < faceCount; ++f) {
            EfkVert tri[3];
            bool ok = true;
            for (int k = 0; k < 3; ++k) {
                const int idx = faces[f].Indexes[k];
                if (idx < 0 || idx >= vertCount) { ok = false; break; }
                const auto &mv = verts[idx];
                transformMat43(inst.SRTMatrix43, mv.Position.X, mv.Position.Y, mv.Position.Z,
                               tri[k].x, tri[k].y, tri[k].z);
                mulColor(inst.AllColor, mv.VColor, tri[k].r, tri[k].g, tri[k].b, tri[k].a);
                tri[k].u = inst.UV.X + mv.UV.X * inst.UV.Width;
                tri[k].v = inst.UV.Y + mv.UV.Y * inst.UV.Height;
            }
            if (ok) emitTri(tri[0], tri[1], tri[2]);
        }
    }
    void EndRendering(const NodeParameter &, void *) override { flushBatch(); }
};

static bool buildEfkProgram() {
    GLuint vs = vita_shader_binary::load(GL_VERTEX_SHADER, "app0:/shaders/efk_v.gxp");
    GLuint fs = vita_shader_binary::load(GL_FRAGMENT_SHADER, "app0:/shaders/efk_f.gxp");
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(prog);
        return false;
    }
    g_efk.prog.handle = prog;
    g_efk.prog.wvp = glGetUniformLocation(prog, "wvp");
    g_efk.prog.pos = glGetAttribLocation(prog, "aPos");
    g_efk.prog.col = glGetAttribLocation(prog, "aColor");
    g_efk.prog.uv = glGetAttribLocation(prog, "aUV");
    g_efk.prog.tex = glGetUniformLocation(prog, "uTex");
    g_efk.prog.emissive = glGetUniformLocation(prog, "uEmissiveScale");
    glUseProgram(prog);
    if (g_efk.prog.tex >= 0) glUniform1i(g_efk.prog.tex, 0);
    return true;
}

} // namespace

bool init() {
    if (g_efk.initialized) return g_efk.available;
    bool ok = false;
    vita_render_thread::runSync([&] {
        if (g_efk.initialized) { ok = g_efk.available; return; }
        g_efk.initialized = true;
        if (!buildEfkProgram()) {
            efkLog("[effekseer] shader load failed; disabled\n");
            g_efk.available = false;
            return;
        }
        const uint32_t whitePx = 0xFFFFFFFFu;
        glGenTextures(1, &g_efk.whiteTex);
        glBindTexture(GL_TEXTURE_2D, g_efk.whiteTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &whitePx);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

        g_efk.manager = Effekseer::Manager::Create(1500);
        if (g_efk.manager.Get() == nullptr) {
            efkLog("[effekseer] Manager::Create failed\n");
            return;
        }
        g_efk.fileIface = Effekseer::MakeRefPtr<VitaFileInterface>();
        g_efk.texLoader = Effekseer::MakeRefPtr<VitaTextureLoader>();
        g_efk.modelLoader = Effekseer::MakeRefPtr<VitaModelLoader>();

        g_efk.manager->SetSpriteRenderer(Effekseer::MakeRefPtr<VitaSpriteRenderer>());
        g_efk.manager->SetRibbonRenderer(Effekseer::MakeRefPtr<VitaRibbonRenderer>());
        g_efk.manager->SetRingRenderer(Effekseer::MakeRefPtr<VitaRingRenderer>());
        g_efk.manager->SetTrackRenderer(Effekseer::MakeRefPtr<VitaTrackRenderer>());
        g_efk.manager->SetModelRenderer(Effekseer::MakeRefPtr<VitaModelRenderer>());
        g_efk.manager->SetTextureLoader(g_efk.texLoader);
        g_efk.manager->SetModelLoader(g_efk.modelLoader);
        g_efk.manager->SetCoordinateSystem(Effekseer::CoordinateSystem::RH);

        g_efk.verts.reserve(EfkState::kMaxVertsPerDraw);
        recomputeVP();
        g_efk.available = true;
        efkLog("[effekseer] native vitaGL renderer ready (max=1500)\n");
        ok = true;
    });
    return ok;
}

void shutdown() {
    vita_render_thread::runSync([] {
        g_efk.effects.clear();
        if (g_efk.texLoader.Get() != nullptr) g_efk.texLoader->ClearCache();
        if (g_efk.modelLoader.Get() != nullptr) g_efk.modelLoader->ClearCache();
        g_efk.manager.Reset();
        g_efk.fileIface.Reset();
        g_efk.texLoader.Reset();
        g_efk.modelLoader.Reset();
        if (g_efk.whiteTex) { glDeleteTextures(1, &g_efk.whiteTex); g_efk.whiteTex = 0; }
        if (g_efk.prog.handle) { glDeleteProgram(g_efk.prog.handle); g_efk.prog = {}; }
        g_efk.initialized = false;
        g_efk.available = false;
    });
}

bool isAvailable() { return g_efk.available; }

int loadEffect(const char *url, float magnification) {
    if (!url || !url[0] || !init()) return 0;
    int id = 0;
    vita_render_thread::runSync([&] {
        const std::u16string u16Path = utf8ToU16(url);
        auto setting = g_efk.manager->GetSetting();
        setting->SetEffectLoader(Effekseer::Effect::CreateEffectLoader(g_efk.fileIface));
        auto effect = Effekseer::Effect::Create(g_efk.manager, u16Path.c_str(), magnification);
        if (effect.Get() == nullptr) {
            efkLog("[effekseer] loadEffect FAILED: %s\n", url);
            return;
        }
        id = g_efk.nextEffectId++;
        g_efk.effects[id] = effect;
        efkLog("[effekseer] loaded id=%d url=%s\n", id, url);
    });
    return id;
}

void releaseEffect(int effectId) {
    vita_render_thread::runSync([effectId] { g_efk.effects.erase(effectId); });
}

int play(int effectId) {
    if (!g_efk.available || g_efk.manager.Get() == nullptr) return -1;
    auto it = g_efk.effects.find(effectId);
    if (it == g_efk.effects.end() || it->second.Get() == nullptr) return -1;
    return (int)g_efk.manager->Play(it->second, 0.0f, 0.0f, 0.0f);
}

void stop(int handleId) {
    if (g_efk.available && g_efk.manager.Get() != nullptr && handleId >= 0)
        g_efk.manager->StopEffect((Effekseer::Handle)handleId);
}

void stopAll() {
    if (g_efk.available && g_efk.manager.Get() != nullptr)
        g_efk.manager->StopAllEffects();
}

bool exists(int handleId) {
    if (!g_efk.available || g_efk.manager.Get() == nullptr || handleId < 0) return false;
    return g_efk.manager->Exists((Effekseer::Handle)handleId);
}

void setLocation(int handleId, float x, float y, float z) {
    if (g_efk.available && g_efk.manager.Get() != nullptr && handleId >= 0)
        g_efk.manager->SetLocation((Effekseer::Handle)handleId, x, y, z);
}

void setRotation(int handleId, float x, float y, float z) {
    if (g_efk.available && g_efk.manager.Get() != nullptr && handleId >= 0)
        g_efk.manager->SetRotation((Effekseer::Handle)handleId, x, y, z);
}

void setScale(int handleId, float x, float y, float z) {
    if (g_efk.available && g_efk.manager.Get() != nullptr && handleId >= 0)
        g_efk.manager->SetScale((Effekseer::Handle)handleId, x, y, z);
}

void setSpeed(int handleId, float speed) {
    if (g_efk.available && g_efk.manager.Get() != nullptr && handleId >= 0)
        g_efk.manager->SetSpeed((Effekseer::Handle)handleId, speed);
}

void update(float deltaFrames) {
    if (!g_efk.available || g_efk.manager.Get() == nullptr) return;
    if (g_efk.manager->GetTotalInstanceCount() == 0) return;
    g_efk.manager->Update(deltaFrames);
}

void setProjectionMatrix(const float *m16) {
    if (!m16) return;
    std::memcpy(g_efk.proj, m16, 16 * sizeof(float));
    recomputeVP();
}

void setCameraMatrix(const float *m16) {
    if (!m16) return;
    std::memcpy(g_efk.cam, m16, 16 * sizeof(float));
    recomputeVP();
}

void drawHandle(dom::Canvas *target, int handleId, int vx, int vy, int vw, int vh) {
    if (!g_efk.available || g_efk.manager.Get() == nullptr || !target || handleId < 0) return;
    if (target->width <= 0 || target->height <= 0 || vw <= 0 || vh <= 0) return;
    if (!g_efk.manager->Exists((Effekseer::Handle)handleId)) return;
    target->hasGpuEntry = 1;
    vita_render_thread::runSync([&] {
        if (!vita_canvas_backend::beginExternalDraw(target, vx, vy, vw, vh)) return;

        // Fold canvas-space viewport (vx, vy, vw, vh) into vpRowMajor so vitaGL
        // keeps glViewport(0, 0, tw, th) (avoiding negative/4096px GXM viewport
        // issues). Also compress clip Z by 0.001 so GXM never Z-clips particles
        // (depth test is off; Effekseer draws painter-ordered).
        float savedVp[16];
        std::memcpy(savedVp, g_efk.vpRowMajor, sizeof(savedVp));
        const float W = (float)target->width;
        const float H = (float)target->height;
        const float sx = (float)vw / W;
        const float tx = 2.0f * ((float)vx + 0.5f * (float)vw) / W - 1.0f;
        const float sy = (float)vh / H;
        const float ty = 2.0f * ((float)vy + 0.5f * (float)vh) / H - 1.0f;
        for (int col = 0; col < 4; ++col) {
            const float wRow = savedVp[12 + col];
            g_efk.vpRowMajor[0 + col] = sx * savedVp[0 + col] + tx * wRow;
            g_efk.vpRowMajor[4 + col] = sy * savedVp[4 + col] + ty * wRow;
            g_efk.vpRowMajor[8 + col] = 0.001f * savedVp[8 + col];
        }

        g_efk.verts.clear();
        g_efk.stateBound = false;
        g_efk.frameVerts = 0;

        g_efk.manager->DrawHandle((Effekseer::Handle)handleId);
        flushBatch();

        std::memcpy(g_efk.vpRowMajor, savedVp, sizeof(savedVp));
        if (g_efk.prog.pos >= 0) glDisableVertexAttribArray(g_efk.prog.pos);
        if (g_efk.prog.col >= 0) glDisableVertexAttribArray(g_efk.prog.col);
        if (g_efk.prog.uv >= 0) glDisableVertexAttribArray(g_efk.prog.uv);

        vita_canvas_backend::endExternalDraw(target);
    });
}

} // namespace vita_effekseer

#else

namespace vita_effekseer {
bool init() { return false; }
void shutdown() {}
bool isAvailable() { return false; }
int loadEffect(const char *, float) { return 0; }
void releaseEffect(int) {}
int play(int) { return -1; }
void stop(int) {}
void stopAll() {}
bool exists(int) { return false; }
void setLocation(int, float, float, float) {}
void setRotation(int, float, float, float) {}
void setScale(int, float, float, float) {}
void setSpeed(int, float) {}
void update(float) {}
void setProjectionMatrix(const float *) {}
void setCameraMatrix(const float *) {}
void drawHandle(dom::Canvas *, int, int, int, int, int) {}
} // namespace vita_effekseer

#endif
