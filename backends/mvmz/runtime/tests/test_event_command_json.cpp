// Build as a standalone C++17 test.
#include "../src/v8shim/event_command_json.h"
#include <cassert>
#include <cstdio>

using lazy_json::command_json::compactCommands;

int main() {
    std::string rows = "[", expected = "[", flat;
    // Quotes, backslashes, commas, nested objects, brackets and Unicode in
    // parameters must survive byte-for-byte, including standalone spaces.
    const std::string parameters = R"json(["a\"b\\c], }",{"x":[null, -0.5, true]},[], "雪\u00e9"])json";
    for (int i = 0; i < 400; ++i) {
        if (i) { rows += ","; expected += ","; }
        rows += "{\"code\":355,\"indent\":12,\"parameters\":" + parameters + "}";
        expected += "355,12," + parameters;
    }
    rows += "]";
    expected += "]";
    assert(compactCommands(rows.data(), rows.size(), flat));
    assert(flat == expected);

    auto fallback = [&](const std::string &s) {
        assert(!compactCommands(s.data(), s.size(), flat));
    };
    fallback("[]");
    fallback("[{\"code\":0,\"indent\":0,\"parameters\":[]}]");
    fallback(std::string(2u << 20, 'x'));
    fallback(rows.substr(0, rows.size() - 1));
    const std::string prefix = rows.substr(0, rows.size() - 1) + ",";
    fallback(prefix + R"({"code":0,"indent":0,"parameters":[],"other":0}])");
    fallback(prefix + R"({"code":0,"indent":0,"parameters":null}])");
    fallback(prefix + R"({"code":0,"indent":0,"parameters":["unfinished] }])");
    fallback(prefix + R"({"indent":0,"code":0,"parameters":[]}])");
    fallback(prefix + R"({"code":0, "indent":0,"parameters":[]}])");
    fallback(prefix + R"({"code":0,"indent":-1,"parameters":[]}])");
    fallback(prefix + R"({"code":"0","indent":1,"parameters":[]}])");
    fallback(prefix + "]");
    std::puts("Event command JSON compaction and fallback checks passed");
}
