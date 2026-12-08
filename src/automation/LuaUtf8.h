// Montage — Lua's file names as UTF-8 on Windows. Lua's C library calls (fopen, freopen, remove, rename, getenv) take
// names in the ANSI code page there, so io.open, io.lines, dofile, loadfile, require, os.remove, os.rename and
// os.getenv failed for any name beyond it. This header is included first in each of Lua's files on Windows (CMake's
// forced include) and sends those calls to wide-character ones taking UTF-8, as Montage's own strings are; text that is
// not UTF-8 is read in the ANSI code page, as before. Elsewhere it does nothing (names are bytes, UTF-8 by custom).
#pragma once

#ifdef _WIN32
#include <stdio.h>
#include <stdlib.h>

FILE* montage_lua_fopen(const char* name, const char* mode);
FILE* montage_lua_freopen(const char* name, const char* mode, FILE* f);
int montage_lua_remove(const char* name);
int montage_lua_rename(const char* from, const char* to);
char* montage_lua_getenv(const char* name);

#ifndef MONTAGE_LUA_UTF8_IMPL
#define fopen montage_lua_fopen
#define freopen montage_lua_freopen
#define remove montage_lua_remove
#define rename montage_lua_rename
#define getenv montage_lua_getenv
#endif
#endif
