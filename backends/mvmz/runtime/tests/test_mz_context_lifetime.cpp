#include "jsbridge.h"
#include "canvas2d.h"
#include "dom_shim.h"

#include <cstdio>
#include <cstring>
#include <limits>

static bool discardsTemporaries(JSContext *ctx, const char *name, const char *script) {
    JSRuntime *rt = JS_GetRuntime(ctx);
    JS_RunGC(rt);
    // Measure reference-count reclamation without an automatic cycle sweep.
    JS_SetGCThreshold(rt, std::numeric_limits<size_t>::max());
    JSMemoryUsage before = {}, after = {}, collected = {};
    JS_ComputeMemoryUsage(rt, &before);
    JSValue value = JS_Eval(ctx, script, std::strlen(script), name, JS_EVAL_TYPE_GLOBAL);
    const bool evaluated = !JS_IsException(value);
    if (!evaluated) {
        JSValue exception = JS_GetException(ctx);
        const char *message = JS_ToCString(ctx, exception);
        std::fprintf(stderr, "%s: %s\n", name, message ? message : "exception");
        JS_FreeCString(ctx, message);
        JS_FreeValue(ctx, exception);
    }
    JS_FreeValue(ctx, value);
    JS_ComputeMemoryUsage(rt, &after);
    JS_RunGC(rt);
    JS_ComputeMemoryUsage(rt, &collected);
    std::printf("%s: objects=%lld->%lld after_gc=%lld\n", name,
                (long long)before.obj_count, (long long)after.obj_count,
                (long long)collected.obj_count);
    // Lazy engine properties can remain rooted; discarded wrappers must not.
    return evaluated && after.obj_count <= collected.obj_count + 4 &&
           collected.obj_count <= before.obj_count + 32;
}

int main(int argc, char **argv) {
    if (argc != 2) return 3;
    dom::Window window;
    canvas2d::init();
    JSRuntime *rt = JS_NewRuntime();
    JSContext *ctx = JS_NewContext(rt);
    jsbridge::install(ctx, &window);
    const auto adapter = jsbridge::evalFile(ctx, argv[1]);
    bool pass = adapter.ok;
    if (!pass) std::fprintf(stderr, "%s\n", adapter.error.c_str());
    if (pass) {
        pass = discardsTemporaries(ctx, "contexts", R"JS(
            (function() {
                for (let i = 0; i < 64; i++) {
                    const canvas = document.createElement('canvas');
                    canvas.width = 64; canvas.height = 64;
                    canvas.getContext('2d');
                }
            })();
        )JS");
        pass = discardsTemporaries(ctx, "gradients", R"JS(
            (function() {
                for (let i = 0; i < 64; i++) {
                    const canvas = document.createElement('canvas');
                    canvas.width = 2; canvas.height = 1;
                    const context = canvas.getContext('2d');
                    const linear = context.createLinearGradient(0, 0, 2, 0);
                    linear.addColorStop(0, 'red');
                    linear.addColorStop(1, 'blue');
                    context.fillStyle = linear;
                    context.fillRect(0, 0, 2, 1);
                    const pixels = context.getImageData(0, 0, 2, 1).data;
                    if (!(pixels[0] > pixels[2] && pixels[0] > pixels[4] && pixels[6] > pixels[2] &&
                          pixels[3] === 255 && pixels[7] === 255))
                        throw Error('gradient color translation changed');
                    context.fillStyle = 'white';
                    const radial = context.createRadialGradient(1, 0, 0, 1, 0, 2);
                    radial.addColorStop(0, 'rgb(20,40,60)');
                    radial.addColorStop(1, '#000');
                }
            })();
        )JS") && pass;
    }
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return pass ? 0 : 1;
}
