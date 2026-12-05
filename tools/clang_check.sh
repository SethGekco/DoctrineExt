#!/bin/bash
# Local syntax check of src/ with clang-18 for i686 MinGW, before pushing (CI builds with MSVC). Not a build:
# YRpp's MSVC inline-asm macros are stubbed and Windows.h is mapped to MinGW's windows.h. Prints the errors
# (and -Wformat warnings) reported in src/ only, then their count; exit 1 if there are any.
# Usage: tools/clang_check.sh [src/.../file.cpp ...]   (default: every .cpp under src/)
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SHIM=$(mktemp -d)
trap 'rm -rf "$SHIM"' EXIT

printf '#pragma once\n#include <windows.h>\n' > "$SHIM/Windows.h"
{
	echo '#pragma once'
	echo '#define _MSVC'
	grep -oE '^#define [A-Za-z_0-9]+(\([^)]*\))?' "$ROOT/YRpp/ASMMacros.h" | grep -v ' _MSVC$' |
		sed -E 's/^#define ([A-Za-z_0-9]+)\(.*$/#define \1(...)/'
} > "$SHIM/ASMMacros.h"

cd "$ROOT" || exit 2
if [ $# -gt 0 ]; then files=("$@"); else mapfile -t files < <(find src -name '*.cpp' | sort); fi

out=$(for f in "${files[@]}"; do
	clang-18 --target=i686-w64-mingw32 -std=c++20 -fsyntax-only -fms-extensions -fms-compatibility -fdelayed-template-parsing -ferror-limit=0 -w -Wformat \
		-I"$SHIM" -Isrc -IYRpp -IPhobos/src -DNDEBUG -DSYR_VER=2 -DHAS_EXCEPTIONS=0 -DNOMINMAX \
		-D_CRT_SECURE_NO_WARNINGS -D_WIN32_WINNT=0x0601 "$f" 2>&1
done | grep -E '^src/[^:]+:[0-9]+:[0-9]+: (error|warning):')
[ -n "$out" ] && echo "$out"
n=$(printf '%s' "$out" | grep -c . || true)
echo "clang_check: $n problem(s) in src/ across ${#files[@]} file(s)"
[ "$n" -eq 0 ]
