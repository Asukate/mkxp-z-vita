#pragma once

#include <string>

namespace vita_rescue {

// Initializes rescue storage for the active game key (<16-hex>).
// Rescue files live at ux0:/data/hardrpg/rescue/<key>.{rescue,meta,json,left,resume,failed}.
void init(const std::string &gameKey);
void shutdown();

bool available();
void setEnabled(bool enabled);
bool enabled();

// Set by crash_rescue_mvmz.js when this game's copies take too long even at
// map changes: rescue stays off for the rest of the session and the in-game
// menu says why. Empty: not paused.
void setPausedNote(const std::string &note);
std::string pausedNote();

// Consumes (unlinks) <base>.resume if present; returns true iff a valid
// rescue payload (.rescue + .meta) exists ready to restore.
bool hasResumeRequest();

// Reads .meta and zlib-inflates .rescue into outMetaJson / outSaveJson.
bool readRescue(std::string &outMetaJson, std::string &outSaveJson);

// Enqueues a background compress+atomic-write job (non-blocking on game thread).
void enqueueFlush(std::string saveJson, std::string metaJson, std::string launcherJson);

// Synchronously settles any pending write and commits either the given snapshot
// or (if saveJson is empty) the latest in-memory checkpoint.
// If markLeft is true, writes <base>.left = "1" (Quick Save semantics).
// If errorMsg is non-empty, populates error and writes ux0:/data/hardrpg/last-error.txt.
bool flushSync(const std::string &saveJson,
               const std::string &metaJson,
               const std::string &launcherJson,
               bool markLeft,
               const std::string &errorMsg);

// Removes rescue files (called on manual in-game save or clean quit).
void clear();

// Writes <base>.failed when resume fails.
void writeFailed(const std::string &reason);

// Writes ux0:/data/hardrpg/last-error.txt so the HardRPG launcher shows the error.
void writeLastError(const std::string &errorMsg);

// True on the background writer thread, or when the rescue lock is taken
// (a fatal error must not then wait for the writer).
bool onWriterThread();

// Save anywhere (in-game menu): numbered states at
// ux0:/data/hardrpg/states/<key>.<slot>.{state,meta}, apart from the game's
// own saves and from the crash copy. Synchronous: the menu waits.
bool writeState(int slot, const std::string &saveJson, const std::string &metaJson);
bool readState(int slot, std::string &outMetaJson, std::string &outSaveJson);
// The slot's meta JSON, empty when the slot is empty.
std::string stateMeta(int slot);

} // namespace vita_rescue
