#include "quickjs.h"
#include <cstdio>

int main() {
    JSRuntime *rt = JS_NewRuntime();
    JSContext *ctx = JS_NewContext(rt);
    printf("ctx created\n");
    JS_FreeContext(ctx);
    printf("ctx freed\n");
    JS_FreeRuntime(rt);
    printf("rt freed\n");
    return 0;
}
