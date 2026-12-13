#include "vita_shader_binary.h"
#include "vita_mem.h"

#include <psp2/gxm.h>

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>

namespace vita_shader_binary {

static bool readFile(const char *path, std::vector<unsigned char> &out) {
    FILE *f = std::fopen(path, "rb");
    if (!f) {
        std::printf("[gxp] unable to open %s\n", path);
        return false;
    }
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (size <= 0) {
        std::fclose(f);
        std::printf("[gxp] empty shader %s\n", path);
        return false;
    }
    out.resize((size_t)size);
    const size_t got = std::fread(out.data(), 1, out.size(), f);
    std::fclose(f);
    if (got != out.size()) {
        std::printf("[gxp] short read %s (%u/%u)\n", path,
                    (unsigned)got, (unsigned)out.size());
        out.clear();
        return false;
    }
    return true;
}

static bool gxpTraceEnabled() {
    static int on = -1;
    if (on < 0) {
        if (!vita_mem::ux0DataMayExist("ux0:/data/gxp_trace.flag")) {
            on = 0;
        } else {
            FILE *f = std::fopen("ux0:/data/gxp_trace.flag", "rb");
            on = f ? 1 : 0;
            if (f) std::fclose(f);
        }
    }
    return on == 1;
}

static void persistStep(const char *path, const char *step, unsigned value = 0) {
    if (!gxpTraceEnabled()) return;
    FILE *f = std::fopen("ux0:/data/gxp_trace.txt", "a");
    if (!f) return;
    std::fprintf(f, "[gxp-step] %s %s value=0x%x\n", path, step, value);
    std::fclose(f);
}

static void persistProgramParameters(const char *path,
                                     const std::vector<unsigned char> &gxp) {
    if (!gxpTraceEnabled() || gxp.empty()) return;

    const SceGxmProgram *program =
        reinterpret_cast<const SceGxmProgram *>(gxp.data());
    const unsigned count = sceGxmProgramGetParameterCount(program);
    const unsigned defaultUniformBytes =
        sceGxmProgramGetDefaultUniformBufferSize(program);

    FILE *f = std::fopen("ux0:/data/gxp_trace.txt", "a");
    if (!f) return;
    std::fprintf(f, "[gxp-params] %s count=%u default_uniform_bytes=%u\n",
                 path, count, defaultUniformBytes);
    for (unsigned i = 0; i < count; ++i) {
        const SceGxmProgramParameter *param =
            sceGxmProgramGetParameter(program, i);
        if (!param) {
            std::fprintf(f, "[gxp-param] %s slot=%u null\n", path, i);
            continue;
        }
        const char *name = sceGxmProgramParameterGetName(param);
        std::fprintf(
            f,
            "[gxp-param] %s slot=%u index=%u name=%s cat=%u container=%u "
            "resource=%u type=%u components=%u array=%u\n",
            path,
            i,
            sceGxmProgramParameterGetIndex(program, param),
            name ? name : "<null>",
            (unsigned)sceGxmProgramParameterGetCategory(param),
            sceGxmProgramParameterGetContainerIndex(param),
            sceGxmProgramParameterGetResourceIndex(param),
            (unsigned)sceGxmProgramParameterGetType(param),
            sceGxmProgramParameterGetComponentCount(param),
            sceGxmProgramParameterGetArraySize(param));
    }
    std::fclose(f);
}

GLuint load(GLenum shaderType, const char *path) {
    persistStep(path, "begin", (unsigned)shaderType);

    std::vector<unsigned char> gxp;
    if (!readFile(path, gxp)) {
        persistStep(path, "read-failed");
        return 0;
    }
    persistStep(path, "read-ok", (unsigned)gxp.size());
    persistProgramParameters(path, gxp);

    const GLenum cgType =
        shaderType == GL_VERTEX_SHADER ? GL_CG_VERTEX_SHADER_EXT :
        shaderType == GL_FRAGMENT_SHADER ? GL_CG_FRAGMENT_SHADER_EXT : 0;
    if (!cgType) {
        std::printf("[gxp] unsupported shader type 0x%x for %s\n",
                    (unsigned)shaderType, path);
        persistStep(path, "bad-type", (unsigned)shaderType);
        return 0;
    }

    // vitaGL's glShaderBinary() consumes its serialized shader-cache form:
    // matrix-uniform count, then that many SceGxmProgram parameter indexes,
    // followed by the raw SceGxmProgram bytes. Look up "wvp" dynamically so
    // any vertex shader (present_v/canvas_v/efk_v) gets the exact slot index.
    uint32_t matrixCount = 0u;
    uint32_t matrixIndex = 2u;
    if (shaderType == GL_VERTEX_SHADER) {
        const SceGxmProgram *program =
            reinterpret_cast<const SceGxmProgram *>(gxp.data());
        const SceGxmProgramParameter *wvpParam =
            sceGxmProgramFindParameterByName(program, "wvp");
        matrixCount = 1u;
        matrixIndex = wvpParam
            ? sceGxmProgramParameterGetIndex(program, wvpParam)
            : 2u;
    }
    const size_t headerSize = sizeof(uint32_t) * (1u + matrixCount);
    std::vector<unsigned char> wrapped(headerSize + gxp.size());
    std::memcpy(wrapped.data(), &matrixCount, sizeof(matrixCount));
    if (matrixCount)
        std::memcpy(wrapped.data() + sizeof(uint32_t),
                    &matrixIndex, sizeof(matrixIndex));
    std::memcpy(wrapped.data() + headerSize, gxp.data(), gxp.size());

    persistStep(path, "before-create", (unsigned)cgType);
    GLuint shader = glCreateShader(cgType);
    persistStep(path, "after-create", shader);
    if (!shader)
        return 0;

    persistStep(path, "before-binary", (unsigned)wrapped.size());
    glShaderBinary(1, &shader, 0, wrapped.data(), (GLsizei)wrapped.size());
    persistStep(path, "after-binary", shader);

    GLint ok = 0;
    persistStep(path, "before-status", shader);
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    persistStep(path, "after-status", (unsigned)ok);
    if (!ok) {
        std::printf("[gxp] rejected %s\n", path);
        glDeleteShader(shader);
        return 0;
    }
    std::printf("[gxp] loaded %s (%u bytes)\n", path, (unsigned)gxp.size());
    persistStep(path, "done", shader);
    return shader;
}

} // namespace vita_shader_binary
