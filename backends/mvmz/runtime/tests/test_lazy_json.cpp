// Lazy command lists must be indistinguishable from JSON.parse once read.
// Usage: lazy_json_test <data files...>
#include "lazy_json.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static std::string slurp(const char *p) {
    FILE *f = std::fopen(p, "rb"); if (!f) return {};
    std::string s; char b[65536]; size_t n;
    while ((n = std::fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
    std::fclose(f); return s;
}
static double mb(JSRuntime *rt) { JSMemoryUsage m; JS_ComputeMemoryUsage(rt, &m); return m.malloc_size / 1048576.0; }
static void logcb(const char *m) { std::fputs(m, stdout); }

static int fail(JSContext *ctx, const char *what) {
    JSValue e = JS_GetException(ctx); const char *s = JS_ToCString(ctx, e);
    std::printf("FAIL %s: %s\n", what, s ? s : "?"); return 1;
}

int main(int argc, char **argv) {
    JSRuntime *rt = JS_NewRuntime();
    JSContext *ctx = JS_NewContext(rt);
    lazy_json::install(ctx, logcb);
    int bad = 0;
    // Semantics on a small synthetic file, forced over the size threshold.
    {
        std::string big = "{\"pad\":\"" + std::string(300 * 1024, 'x') + "\",\"pages\":[{\"a\":1,\"list\":[";
        for (int i = 0; i < 100; ++i) big += "{\"code\":401,\"indent\":0,\"parameters\":[\"h\\u00e9llo \\\"q\\\" ]\"]},";
        big += "{\"code\":0,\"indent\":0,\"parameters\":[]}],\"z\":2}]}";
        JSValue g = JS_GetGlobalObject(ctx);
        JS_SetPropertyStr(ctx, g, "__t", JS_NewStringLen(ctx, big.data(), big.size()));
        const char *src =
            "var o=JSON.parse(__t), p=o.pages[0];"
            "var r=[];"
            "r.push(JSON.stringify(Object.keys(p))==='[\"a\",\"list\",\"z\"]');"
            "r.push(typeof Object.getOwnPropertyDescriptor(p,'list').get==='function');"
            "var l=p.list; r.push(Array.isArray(l)&&l.length===101&&l[0].parameters[0]==='h\\u00e9llo \"q\" ]');"
            "r.push(p.list===l && 'value' in Object.getOwnPropertyDescriptor(p,'list'));"
            "var o2=JSON.parse(__t); o2.pages[0].list=[1]; r.push(o2.pages[0].list.length===1);"
            "r.push(JSON.stringify(JSON.parse(__t))===JSON.stringify(eval('('+__t+')')));"
            "r.push((function(){try{JSON.parse(__t+'x');return false}catch(e){return e instanceof SyntaxError}})());"
            "r.join(',')";
        JSValue v = JS_Eval(ctx, src, std::strlen(src), "<t>", 0);
        if (JS_IsException(v)) bad |= fail(ctx, "synthetic");
        else { const char *s = JS_ToCString(ctx, v); std::printf("synthetic: %s\n", s);
               if (std::strstr(s, "false")) bad = 1; JS_FreeCString(ctx, s); }
        JS_FreeValue(ctx, v); JS_FreeValue(ctx, g);
    }
    for (int i = 1; i < argc; ++i) {
        std::string text = slurp(argv[i]);
        JSValue g = JS_GetGlobalObject(ctx);
        JS_SetPropertyStr(ctx, g, "__t", JS_NewStringLen(ctx, text.data(), text.size()));
        JS_RunGC(rt);
        double m0 = mb(rt);
        lazy_json::setEnabled(false);
        JSValue eager = JS_Eval(ctx, "JSON.parse(__t)", 15, "<e>", 0);
        JS_RunGC(rt); double m1 = mb(rt);
        lazy_json::setEnabled(true);
        JSValue lazy = JS_Eval(ctx, "JSON.parse(__t)", 15, "<l>", 0);
        JS_RunGC(rt); double m2 = mb(rt);
        if (JS_IsException(eager) || JS_IsException(lazy)) { bad |= fail(ctx, argv[i]); continue; }
        JS_SetPropertyStr(ctx, g, "__e", eager); JS_SetPropertyStr(ctx, g, "__l", lazy);
        const char *cmp = "JSON.stringify(__e)===JSON.stringify(__l)";
        JSValue same = JS_Eval(ctx, cmp, std::strlen(cmp), "<c>", 0);
        JS_RunGC(rt); double m3 = mb(rt);
        bool ok = JS_ToBool(ctx, same) == 1;
        bad |= !ok;
        std::printf("%s: eager=+%.1fMB lazy=+%.1fMB lazy-after-full-read=+%.1fMB identical=%s\n",
                    argv[i], m1 - m0, m2 - m1, m3 - m1, ok ? "yes" : "NO");
        JS_FreeValue(ctx, same);
        JS_SetPropertyStr(ctx, g, "__e", JS_UNDEFINED); JS_SetPropertyStr(ctx, g, "__l", JS_UNDEFINED);
        JS_FreeValue(ctx, g);
    }
    lazy_json::Stats st = lazy_json::stats();
    std::printf("stats parses=%u deferred=%u materialized=%u raw=%lluKB packed=%lluKB\n",
                st.parses, st.deferred, st.materialized,
                (unsigned long long)st.rawBytes / 1024, (unsigned long long)st.packedBytes / 1024);
    std::printf(bad ? "RESULT FAIL\n" : "RESULT PASS\n");
    return bad;
}
