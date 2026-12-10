#ifndef HARDRPG_VITA_EXIT_GUARD_H
#define HARDRPG_VITA_EXIT_GUARD_H

// Armed while a game runs: a process exit that skips the engine's shutdown
// (abort, uncaught C++ exception, Ruby exit!, _exit) writes an error report.
void vitaExitGuardArm();
// The game ended through the engine (quit, error report, return to launcher).
void vitaExitGuardDisarm();
// Crash-rescue file base, so the report can say whether a copy was kept.
void vitaExitGuardSetRescueBase(const char *base);

#endif
