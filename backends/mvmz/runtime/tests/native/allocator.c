#include "quickjs.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void allocations(size_t block, int count) {
    JSRuntime *rt = JS_NewRuntime();
    assert(rt);
    JSMemoryUsage before, after;
    JS_ComputeMemoryUsage(rt, &before);
    JS_SetMemoryLimit(rt, 1024 * 1024);
    void *ptrs[20000] = {0};
    int n = 0;
    for (; n < count; ++n) {
        ptrs[n] = js_malloc_rt(rt, block);
        if (!ptrs[n]) break;
        memset(ptrs[n], 0x5a, block);
    }
    JS_ComputeMemoryUsage(rt, &after);
    printf("block=%lu count=%d payload=%lu accounted=%lld\n",
           (unsigned long)block, n, (unsigned long)(block * n), (long long)after.malloc_size);
    assert(n < count);
    assert(after.malloc_size >= (int64_t)(n * block));
    assert(after.malloc_size <= 1024 * 1024 + 64);
    for (int i = 0; i < n; ++i) js_free_rt(rt, ptrs[i]);
    JS_RunGC(rt);
    JS_ComputeMemoryUsage(rt, &after);
    assert(after.malloc_size == before.malloc_size);
    JS_FreeRuntime(rt);
}

int main(void) {
    allocations(65536, 40);
    allocations(96, 20000);
    JSRuntime *rt = JS_NewRuntime();
    JSContext *ctx = JS_NewContext(rt);
    assert(ctx);
    JSMemoryUsage before, after;
    JS_ComputeMemoryUsage(rt, &before);
    void *p = js_malloc_rt(rt, 65536);
    assert(p && js_malloc_usable_size_rt(rt, p) >= 65536);
    p = js_realloc_rt(rt, p, 131072);
    assert(p);
    JS_ComputeMemoryUsage(rt, &after);
    assert(after.malloc_size >= before.malloc_size + 131072);
    p = js_realloc_rt(rt, p, 32768);
    assert(p);
    js_free_rt(rt, p);
    JS_ComputeMemoryUsage(rt, &after);
    assert(after.malloc_size == before.malloc_size);
    JS_SetMemoryLimit(rt, 1024 * 1024);
    const char *code = "globalThis.held=[]; let n=0; try { for(;n<40;n++) held.push(new ArrayBuffer(65536)); } catch(e) {} n";
    JSValue v = JS_Eval(ctx, code, strlen(code), "limit", JS_EVAL_TYPE_GLOBAL);
    int n = 0;
    assert(!JS_IsException(v) && JS_ToInt32(ctx, &n, v) == 0);
    assert(n > 0 && n < 16);
    JS_ComputeMemoryUsage(rt, &after);
    assert(after.malloc_size >= n * 65536);
    JS_FreeValue(ctx, v);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    puts("allocator PASS");
}
