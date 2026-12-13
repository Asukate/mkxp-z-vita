#pragma once

#include "quickjs.h"
#include <cstdint>
#include <string>

// Lazy RPG Maker event command lists.
//
// RPG Maker MV/MZ data files (Troops, CommonEvents, MapXXX) are mostly event
// command lists: arrays of {"code":..,"indent":..,"parameters":[..]}. Parsed
// into QuickJS objects they take ~4x the file size (F&H Troops.json: 12 MB of
// text, 45 MB of heap), yet a list is only read when its event runs.
//
// install() wraps JSON.parse. For large inputs, every "list" array of command
// objects (1 KB or more) is cut out of the text, deflated, and the property
// becomes a getter/setter pair. The first read inflates and parses that slice
// with the same QuickJS JSON parser, then redefines the property as a plain
// data property, so later reads and writes are ordinary. Game files are not
// touched; small inputs and calls with a reviver use the original JSON.parse.
namespace lazy_json {

struct Stats {
    uint32_t parses = 0;          // large parses that deferred at least one list
    uint32_t deferred = 0;        // lists turned into getters
    uint32_t materialized = 0;    // lists parsed on first access
    uint64_t rawBytes = 0;        // JSON text of all deferred lists
    uint64_t packedBytes = 0;     // deflated size kept in memory
};

typedef void (*LogFn)(const char *msg);

// Replaces JSON.parse on ctx's global JSON object. log may be null.
void install(JSContext *ctx, LogFn log);
void setEnabled(bool enabled);
// V8 build: called with every XHR text response; for big .json files it
// records where the command lists are so JSON.parse can defer them
// (path = the file on disk). The QuickJS build defers in JSON.parse itself.
void registerXhrText(JSContext *ctx, const std::string &path, const uint8_t *data,
                     size_t size, JSValueConst fullText);

// Thread-safe off-main-thread preparation for V8 lazy JSON: scans command
// lists and populates compressed list caches without touching JS/V8 state.
struct PreparedXhr;
PreparedXhr *prepareXhrText(const std::string &path, const uint8_t *data, size_t size);
void commitPreparedXhr(JSContext *ctx, PreparedXhr *prep, JSValueConst fullText);
void freePreparedXhr(PreparedXhr *prep);
Stats stats();

} // namespace lazy_json
