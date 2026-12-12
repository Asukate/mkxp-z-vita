#pragma once
#include <cstddef>
#include <cstring>
#include <string>

namespace lazy_json {
namespace command_json {
inline size_t skipString(const char *s, size_t i, size_t n) {
    for (++i; i < n; ++i) {
        if (s[i] == '\\') { ++i; continue; }
        if (s[i] == '"') return i + 1;
    }
    return n;
}
inline size_t skipValue(const char *s, size_t i, size_t n) {
    int depth = 0;
    while (i < n) {
        const char c = s[i];
        if (c == '"') { i = skipString(s, i, n); continue; }
        if (c == '[' || c == '{') ++depth;
        else if ((c == ']' || c == '}') && --depth == 0) return i + 1;
        ++i;
    }
    return n;
}

template <size_t N>
inline bool take(const char *s, size_t &i, size_t n, const char (&token)[N]) {
    if (n - i < N - 1 || std::memcmp(s + i, token, N - 1)) return false;
    i += N - 1;
    return true;
}

// MV repeats the same three property names on every event command. Only
// strip those literal keys from the exact minified form. Keep the original
// parameter arrays as JSON, including nested objects, escapes and Unicode.
inline bool compactCommands(const char *s, size_t n, std::string &out) {
    if (n < 16384 || n > (1u << 20) || s[0] != '[' || s[n - 1] != ']') return false;
    size_t i = 1;
    auto number = [&]() {
        const size_t start = i;
        while (i < n && s[i] >= '0' && s[i] <= '9') ++i;
        if (start == i) return false;
        out.append(s + start, i - start);
        out.push_back(',');
        return true;
    };
    out.clear();
    out.reserve(n / 2);
    out.push_back('[');
    for (;;) {
        if (!take(s, i, n, "{\"code\":") || !number() ||
            !take(s, i, n, ",\"indent\":") || !number() ||
            !take(s, i, n, ",\"parameters\":") || i >= n || s[i] != '[') return false;
        const size_t end = skipValue(s, i, n);
        if (end >= n - 1 || s[end - 1] != ']' || s[end] != '}') return false;
        out.append(s + i, end - i);
        i = end + 1;
        if (i == n - 1) break;
        if (s[i++] != ',') return false;
        out.push_back(',');
    }
    out.push_back(']');
    return true;
}
} // namespace command_json
} // namespace lazy_json
