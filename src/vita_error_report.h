#ifndef HARDRPG_VITA_ERROR_REPORT_H
#define HARDRPG_VITA_ERROR_REPORT_H
#include <cstddef>
#include <string>

// Fixed report storage is reserved before gameplay. Normal sampling is opt-in.
size_t vitaMemorySnapshot(char *destination, size_t capacity);
// vitaGL free space from its counters and from a full heap walk (slow; checks only).
size_t vitaVglFreeCheck(char *destination, size_t capacity);
/* Free graphics memory, VRAM and RAM pools together (cheap: no heap walk). */
size_t vitaGraphicsFreeBytes();
void vitaErrorSessionStart(const char *gameFolder, int rgssVersion);
void vitaErrorImageStart();
void vitaErrorMemoryEvent(const char *phase, const char *filename);
void vitaErrorReportBegin();
void vitaErrorReportAppend(const char *text, size_t size);
void vitaErrorReportFormat(const char *format, ...);
// True once a report was written since vitaErrorSessionStart.
bool vitaErrorReportSavedThisSession();
bool vitaErrorReportSave(const char *directory = "ux0:/data/hardrpg");
bool vitaWriteErrorReport(const std::string &text,
                         const char *directory = "ux0:/data/hardrpg");
// Writes path.tmp, then puts it in place of path. Allocates nothing, so it
// also works after an out-of-memory error.
bool vitaWriteFileReplacing(const char *path, const char *data, size_t size);
#endif
