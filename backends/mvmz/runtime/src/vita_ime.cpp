#include "vita_ime.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include <psp2/common_dialog.h>
#include <psp2/ctrl.h>
#include <psp2/gxm.h>
#include <psp2/ime_dialog.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/sysmodule.h>
#include <vitaGL.h>

extern "C" void vita_log(const char *msg);

namespace {
bool g_imeDialogActive = false;

std::vector<uint16_t> utf8ToUtf16(const std::string &s, size_t maxUnits) {
    std::vector<uint16_t> out;
    out.reserve(std::min(s.size(), maxUnits) + 1);
    size_t i = 0;
    const size_t n = s.size();
    while (i < n && out.size() < maxUnits) {
        uint32_t cp = 0;
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            cp = c;
            ++i;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < n) {
            cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < n) {
            cp = ((c & 0x0F) << 12) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(s[i + 2]) & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < n) {
            cp = ((c & 0x07) << 18) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
                 ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(s[i + 3]) & 0x3F);
            i += 4;
        } else {
            ++i;
            continue;
        }
        if (cp <= 0xFFFF) {
            out.push_back(static_cast<uint16_t>(cp));
        } else if (cp <= 0x10FFFF && out.size() + 2 <= maxUnits) {
            cp -= 0x10000;
            out.push_back(static_cast<uint16_t>(0xD800 + (cp >> 10)));
            out.push_back(static_cast<uint16_t>(0xDC00 + (cp & 0x3FF)));
        }
    }
    out.push_back(0);
    return out;
}

std::string utf16ToUtf8(const uint16_t *src, size_t maxUnits) {
    std::string out;
    for (size_t i = 0; i < maxUnits && src[i] != 0; ++i) {
        uint32_t cp = src[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < maxUnits &&
            src[i + 1] >= 0xDC00 && src[i + 1] <= 0xDFFF) {
            cp = 0x10000 + (((cp - 0xD800) << 10) | (src[++i] - 0xDC00));
        }
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}
} // namespace

// The pinned vitaGL swap chain composites common dialogs into the displayed
// front buffer while queuing the back buffer next. Redirect to the queued back
// buffer while SceImeDialog owns presentation.
extern "C" {
extern unsigned int gxm_back_buffer_index;
extern void *gxm_color_surfaces_addr[];
extern SceGxmSyncObject *gxm_sync_objects[];
int __real_sceCommonDialogUpdate(const SceCommonDialogUpdateParam *param);
int __wrap_sceCommonDialogUpdate(const SceCommonDialogUpdateParam *param) {
    if (!g_imeDialogActive || !param)
        return __real_sceCommonDialogUpdate(param);
    SceCommonDialogUpdateParam queued = *param;
    queued.renderTarget.colorSurfaceData =
        gxm_color_surfaces_addr[gxm_back_buffer_index];
    queued.displaySyncObject = gxm_sync_objects[gxm_back_buffer_index];
    return __real_sceCommonDialogUpdate(&queued);
}
}

namespace vita_ime {

bool isActive() { return g_imeDialogActive; }

bool open(const std::string &title,
          const std::string &initial,
          int maxLen,
          bool numericOnly,
          const std::function<void()> &repaint,
          std::string &out) {
    if (g_imeDialogActive)
        return false;

    const int clampedMax = std::max(1, std::min(maxLen > 0 ? maxLen : 128, 128));
    bool loadedModule = sceSysmoduleIsLoaded(SCE_SYSMODULE_IME) < 0;
    if (loadedModule && sceSysmoduleLoadModule(SCE_SYSMODULE_IME) < 0) {
        vita_log("[ime] failed to load SCE_SYSMODULE_IME\n");
        return false;
    }

    auto title16 = utf8ToUtf16(title.empty() ? "Input" : title, 64);
    auto init16 = utf8ToUtf16(initial, static_cast<size_t>(clampedMax));
    init16.resize(static_cast<size_t>(clampedMax) + 1, 0);
    uint16_t resultText[129]{};

    SceImeDialogParam param;
    sceImeDialogParamInit(&param);
    param.type = numericOnly ? SCE_IME_TYPE_NUMBER : SCE_IME_TYPE_DEFAULT;
    param.option = SCE_IME_OPTION_NO_AUTO_CAPITALIZATION;
    param.dialogMode = SCE_IME_DIALOG_DIALOG_MODE_WITH_CANCEL;
    param.textBoxMode = SCE_IME_DIALOG_TEXTBOX_MODE_WITH_CLEAR;
    param.title = title16.data();
    param.initialText = init16.data();
    param.inputTextBuffer = resultText;
    param.maxTextLength = static_cast<SceUInt32>(clampedMax);

    glFinish();
    const int initRc = sceImeDialogInit(&param);
    if (initRc < 0) {
        char buf[96];
        std::snprintf(buf, sizeof buf, "[ime] sceImeDialogInit failed rc=0x%08x\n",
                      static_cast<unsigned>(initRc));
        vita_log(buf);
        if (loadedModule)
            sceSysmoduleUnloadModule(SCE_SYSMODULE_IME);
        return false;
    }

    g_imeDialogActive = true;
    while (sceImeDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_RUNNING) {
        if (repaint) repaint();
        vglSwapBuffers(GL_TRUE);
        sceGxmDisplayQueueFinish();
        sceKernelDelayThread(16000);
    }

    SceImeDialogResult result{};
    const int resRc = sceImeDialogGetResult(&result);
    const bool accepted = (resRc >= 0 &&
                           result.result == SCE_COMMON_DIALOG_RESULT_OK &&
                           result.button == SCE_IME_DIALOG_BUTTON_ENTER);
    if (accepted)
        out = utf16ToUtf8(resultText, static_cast<size_t>(clampedMax) + 1);

    sceImeDialogTerm();
    g_imeDialogActive = false;
    if (loadedModule)
        sceSysmoduleUnloadModule(SCE_SYSMODULE_IME);

    // Drain any held confirm/cancel button so the game doesn't act on it.
    for (int i = 0; i < 60; ++i) {
        SceCtrlData pad{};
        sceCtrlPeekBufferPositive(0, &pad, 1);
        if (!pad.buttons) break;
        if (repaint) repaint();
        vglSwapBuffers(GL_FALSE);
        sceKernelDelayThread(16000);
    }
    return accepted;
}

} // namespace vita_ime
