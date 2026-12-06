// JS_V8_NewExternalStringUtf8 must give exactly the string JS_NewStringLen
#include <cstring>
// gives, and JSON.parse must read it the same way.
// Usage: v8_external_string_test [json files...]
#include "quickjs.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

static bool same(JSContext *ctx, const std::string &label, const std::string &bytes) {
    JSValue a = JS_V8_NewExternalStringUtf8(ctx, bytes.data(), bytes.size());
    JSValue b = JS_NewStringLen(ctx, bytes.data(), bytes.size());
    const char *src =
        "(function (a, b) {"
        "  if (a !== b || a.length !== b.length) return 'string differs';"
        "  var pa, pb; try { pa = JSON.stringify(JSON.parse(a)); } catch (e) { pa = 'E:' + e.message; }"
        "  try { pb = JSON.stringify(JSON.parse(b)); } catch (e) { pb = 'E:' + e.message; }"
        "  return pa === pb ? 'ok' : 'parse differs'; })";
    JSValue fn = JS_Eval(ctx, src, std::strlen(src), "<test>", JS_EVAL_TYPE_GLOBAL);
    JSValue args[2] = {a, b};
    JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 2, args);
    const char *s = JS_ToCString(ctx, r);
    const bool ok = s && std::string(s) == "ok";
    std::printf("%-40s %8zu bytes: %s\n", label.c_str(), bytes.size(), s ? s : "exception");
    JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, a);
    JS_FreeValue(ctx, b);
    return ok;
}

int main(int argc, char **argv) {
    JSRuntime *rt = JS_NewRuntime();
    JSContext *ctx = JS_NewContext(rt);
    bool ok = true;
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"ascii json", "{\"a\":[1,2,3],\"b\":\"text\"}"},
        {"latin1", "[\"caf\xc3\xa9 na\xc3\xafve \xc2\xbf\"]"},
        {"cjk", "[\"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e \xe2\x80\xa6\"]"},
        {"emoji (surrogate pair)", "[\"a\xf0\x9f\x98\x80z\"]"},
        {"truncated sequence", "[\"a\xe2\x82\"]"},
        {"lone continuation", "[\"a\x80z\"]"},
        {"overlong", "[\"\xc0\xaf\"]"},
        {"surrogate encoded", "[\"\xed\xa0\x80\"]"},
        {"truncated at end", "\"ab\xf0\x9f\x98"},
    };
    for (const auto &c : cases) ok = same(ctx, c.first, c.second) && ok;
    for (int i = 1; i < argc; ++i) {
        std::ifstream f(argv[i], std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        ok = same(ctx, argv[i], ss.str()) && ok;
    }
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    std::printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
