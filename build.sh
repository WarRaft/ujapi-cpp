#!/usr/bin/env bash
# Builds ujapi.exe and ujapi.dll into build/ (MinGW-w64 i686 on macOS or
# Linux; on Windows use CMake with MSVC: cmake -B build -A Win32).
set -euo pipefail
cd "$(dirname "$0")"
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-i686.cmake -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build -j
ls -l build/ujapi.exe build/ujapi.dll
