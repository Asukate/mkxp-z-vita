// gc_repro.cpp - minimal repro for the QuickJS GC assertion.
#include "jsbridge.h"
#include "host_fs.h"
#include "dom_shim.h"
#include <cstdio>
#include <cstring>
#include <string>

static dom::Window g_win;

int main(int argc, char **argv) {
    std::string root = (argc > 1) ? argv[1]
                                  : "game/www";
    host::hostimpl::setGameRoot(root);
    g_win.gameRoot = root;

    JSRuntime *rt = JS_NewRuntime();
    JSContext *ctx = JS_NewContext(rt);
    jsbridge::install(ctx, &g_win);

    const char *scripts[] = {
        "js/plugins.js",
    };
    for (const char *s : scripts) {
        printf("== eval %s\n", s);
        fflush(stdout);
        jsbridge::BootResult r = jsbridge::evalFile(ctx, root + "/" + s);
        printf("== result %s: %s\n", s, r.ok ? "OK" : r.error.c_str());
        fflush(stdout);
    }
    printf("all done\n");
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return 0;
}
