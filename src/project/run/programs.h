/*
 * The programs a build made, found for the commands Build / Run / F5 run on Windows (GLib-only): cmd
 * has no find, sed or sort, so its scripts ask t-code ("t-code --find-program", "--cargo-program").
 */
#pragma once

#include <glib.h>
#include <stdio.h>

/* The program a build made under dir: the one named after the CMake project (dir's CMakeCache.txt)
 * anywhere under dir, else the newest one with no "test" in its path, else the newest one. CMake's
 * and Meson's own folders and shared libraries are left out. On Windows a program is a .exe file,
 * elsewhere an executable file. NULL when there is none. */
char *programs_find(const char *dir);

/* The last program cargo built, read from its JSON lines on in ("--message-format=
 * json-render-diagnostics"); the compiler's messages in them, and any other line, go to out as cargo
 * would print them. NULL when cargo built no program. */
char *programs_cargo(FILE *in, FILE *out);
