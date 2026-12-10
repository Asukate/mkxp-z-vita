/* Win32 bitmap helper DLL stand-ins (see bitmap-dll.cpp). Vita only. */
#ifndef HARDRPG_BITMAP_DLL_H
#define HARDRPG_BITMAP_DLL_H

#include <string>

#if defined(__vita__) || defined(__psp2__)
#include <ruby.h>

enum { BitmapDllNone = 0, BitmapDllTktk = 1, BitmapDllBado = 2, BitmapDllTrgssx = 3 };

/* Which stand-in serves a DLL, by its lower-case name without ".dll". */
int hardrpgBitmapDllKind(const std::string &base);
/* False when the function is not one the stand-in knows. */
bool hardrpgBitmapDllCall(int kind, const char *name, VALUE args, VALUE *result);
#endif

#endif
