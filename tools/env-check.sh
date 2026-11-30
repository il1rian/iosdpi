#!/usr/bin/env bash
# Environment probe for the iosdpi build. LF only.
set -u
for t in clang gcc cc make cmake python3 openssl git curl xxd; do
  if command -v "$t" >/dev/null 2>&1; then
    echo "OK      $t -> $(command -v "$t")"
  else
    echo "MISSING $t"
  fi
done
echo "---"
echo "make:    $(make --version 2>/dev/null | head -1)"
echo "cmake:   $(cmake --version 2>/dev/null | head -1)"
echo "python3: $(python3 --version 2>&1)"
echo "openssl: $(openssl version 2>&1)"
echo "asan:    $(clang -print-file-name=libclang_rt.asan-x86_64.a)"
echo "ubsan:   $(clang -print-file-name=libclang_rt.ubsan_standalone-x86_64.a)"
echo "nproc:   $(nproc)"
