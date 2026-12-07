"""Linker flags for the host's linker, for the tests that compile and link small programs themselves.

GNU ld and lld drop unreferenced sections with --gc-sections (the tests compile with -ffunction-sections and
-fdata-sections for it); Apple's ld64 has no such option and does the same with -dead_strip. --exclude-all-symbols
is the MinGW lld option that keeps the executable's symbols out of its export table, which only PE has.
"""
import os
import sys

DARWIN = sys.platform == 'darwin'

GC_SECTIONS = ['-Wl,-dead_strip'] if DARWIN else ['-Wl,--gc-sections']
GC_SECTIONS_NO_EXPORTS = (['-Wl,--gc-sections,--exclude-all-symbols'] if os.name == 'nt'
                          else GC_SECTIONS)

# The host's runtime/platform source and what it links against beyond libc: win32.c's import libraries, linux.c's
# libdl and pthreads, darwin.c's SDL3 (clipboard, through the same library the game links) and CoreFoundation
# (the system language and locale), as tools/build_game.py links them.
if os.name == 'nt':
    PLATFORM_SOURCE = 'win32.c'
    PLATFORM_LIBS = ['-lwinmm', '-lbcrypt', '-lpdh', '-lpsapi', '-lshell32', '-lrstrtmgr']
elif DARWIN:
    PLATFORM_SOURCE = 'darwin.c'
    PLATFORM_LIBS = ['-lSDL3', '-framework', 'CoreFoundation', '-pthread']
else:
    PLATFORM_SOURCE = 'linux.c'
    PLATFORM_LIBS = ['-ldl', '-pthread']
